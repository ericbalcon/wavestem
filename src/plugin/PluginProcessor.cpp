#include "PluginProcessor.h"
#ifndef WAVESTEM_NO_EDITOR
 #include "PluginEditor.h"
#endif
#include <cmath>
#include <thread>

using namespace wavestem;

static const char* kStemNames[] = {"Vocals", "Drums", "Bass", "Other"};
static const char* kDnNames[] = {"Voice", "Noise"};
static const int kDemucsIndex[] = {3, 0, 1, 2};            // UI lane -> model source (drums, bass, other, vocals)

// ------------------------------------------------------------------ parameters
juce::AudioProcessorValueTreeState::ParameterLayout WaveStemProcessor::layout() {
    juce::AudioProcessorValueTreeState::ParameterLayout l;
    const char* nm[] = {"Lane 1 (Vocals/Voice)", "Lane 2 (Drums/Noise)", "Lane 3 (Bass)", "Lane 4 (Other)"};
    for (int i = 0; i < kLanes; ++i) {
        auto id = juce::String(i);
        l.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID("lvl" + id, 1), juce::String(nm[i]) + " Level",
                                                          juce::NormalisableRange<float>(-60.f, 12.f, 0.1f), 0.f, juce::AudioParameterFloatAttributes().withLabel("dB")));
        l.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID("pan" + id, 1), juce::String(nm[i]) + " Pan",
                                                          juce::NormalisableRange<float>(-1.f, 1.f, 0.01f), 0.f));
        l.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID("mute" + id, 1), juce::String(nm[i]) + " Mute", false));
        l.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID("solo" + id, 1), juce::String(nm[i]) + " Solo", false));
    }
    l.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID("master", 1), "Master",
                                                      juce::NormalisableRange<float>(-60.f, 6.f, 0.1f), 0.f, juce::AudioParameterFloatAttributes().withLabel("dB")));
    return l;
}

juce::AudioProcessor::BusesProperties WaveStemProcessor::buses() {
    auto b = BusesProperties().withOutput("Mix", juce::AudioChannelSet::stereo(), true);
    if (! juce::JUCEApplicationBase::isStandaloneApp())                  // one stereo output per stem for DAW routing
        for (auto* n : kStemNames) b = b.withOutput(n, juce::AudioChannelSet::stereo(), false);
    return b;
}

WaveStemProcessor::WaveStemProcessor()
    : AudioProcessor(buses()), Thread("WaveStem worker"), apvts(*this, nullptr, "WaveStem", layout()) {
    for (int i = 0; i < kLanes; ++i) {
        auto id = juce::String(i);
        pLevel[i] = apvts.getRawParameterValue("lvl" + id); pPan[i] = apvts.getRawParameterValue("pan" + id);
        pMute[i] = apvts.getRawParameterValue("mute" + id); pSolo[i] = apvts.getRawParameterValue("solo" + id);
    }
    pMaster = apvts.getRawParameterValue("master");
    for (auto& v : vu) v = 0.f;
    sessionId = juce::Uuid().toString();
    uiSettings = juce::var(new juce::DynamicObject());
    startThread(juce::Thread::Priority::normal);
    post({Job::Resnap});
    // test hook (CI screenshots): WAVESTEM_AUTOLOAD=<file> loads and separates a file at start-up
    auto autoload = juce::SystemStats::getEnvironmentVariable("WAVESTEM_AUTOLOAD", {});
    if (autoload.isNotEmpty() && juce::File(autoload).existsAsFile()) { uiLoadFile(juce::File(autoload)); uiProcess("stems", 0.25f, 100.f, 0.f); }
}

WaveStemProcessor::~WaveStemProcessor() {
    cancel = true;
    signalThreadShouldExit();
    notify();
    stopThread(60000);
}

bool WaveStemProcessor::isBusesLayoutSupported(const BusesLayout& l) const {
    if (l.getMainOutputChannelSet() != juce::AudioChannelSet::stereo()) return false;
    for (int i = 1; i < l.outputBuses.size(); ++i) {
        auto s = l.outputBuses[i];
        if (! s.isDisabled() && s != juce::AudioChannelSet::stereo()) return false;
    }
    return l.inputBuses.isEmpty() || l.getMainInputChannelSet().isDisabled() || l.getMainInputChannelSet() == juce::AudioChannelSet::stereo();
}

void WaveStemProcessor::prepareToPlay(double sampleRate, int) {
    for (int i = 0; i < kLanes; ++i) { gainL[i].reset(sampleRate, 0.02); gainR[i].reset(sampleRate, 0.02); }
    master.reset(sampleRate, 0.02);
    if (std::abs(hostRate.load() - sampleRate) > 0.5) { hostRate = sampleRate; post({Job::Resnap}); }
}

// ------------------------------------------------------------------ audio
void WaveStemProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) {
    juce::ScopedNoDenormals nd;
    const int n = buffer.getNumSamples();
    auto mainOut = getBusBuffer(buffer, false, 0);
    for (int c = 0; c < buffer.getNumChannels(); ++c) buffer.clear(c, 0, n);

    std::shared_ptr<Snapshot> s;
    {
        juce::SpinLock::ScopedTryLockType tl(snapLock);
        if (tl.isLocked()) s = snap;
    }
    const double sr = getSampleRate() > 0 ? getSampleRate() : 44100.0;

    // transport: the host wins while it plays; otherwise the UI transport
    bool hostPlays = false; double hostT = 0;
    if (auto* ph = getPlayHead()) if (auto p = ph->getPosition()) {
        hostPlays = p->getIsPlaying();
        if (auto t = p->getTimeInSeconds()) hostT = *t;
    }
    hostPlayingFlag = hostPlays;
    double sk = seekTo.exchange(-1.0);
    if (sk >= 0) posSec = sk;
    bool play = hostPlays || playing.load();
    double t0 = hostPlays ? hostT : posSec.load();

    // lane gains
    bool anySolo = false;
    for (int i = 0; i < kLanes; ++i) anySolo = anySolo || pSolo[i]->load() > 0.5f;
    for (int i = 0; i < kLanes; ++i) {
        const bool on = pMute[i]->load() < 0.5f && (! anySolo || pSolo[i]->load() > 0.5f);
        const float lv = pLevel[i]->load(), g = (on && lv > -59.95f) ? juce::Decibels::decibelsToGain(lv) : 0.f;
        const float pn = pPan[i]->load();
        gainL[i].setTargetValue(g * (pn > 0 ? 1 - pn : 1.f));
        gainR[i].setTargetValue(g * (pn < 0 ? 1 + pn : 1.f));
    }
    const float mv = pMaster->load();
    master.setTargetValue(mv > -59.95f ? juce::Decibels::decibelsToGain(mv) : 0.f);

    float pk[2] = {0, 0}; double rms[2] = {0, 0};
    if (play && s && s->count > 0) {
        const double ratio = s->sr / sr;                          // snapshot samples per output sample
        const double start = t0 * s->sr;
        float* mo[2] = {mainOut.getWritePointer(0), mainOut.getWritePointer(mainOut.getNumChannels() > 1 ? 1 : 0)};
        for (int i = 0; i < s->count && i < kLanes; ++i) {
            float* aux[2] = {nullptr, nullptr};
            if (getBusCount(false) > i + 1) {
                auto ab = getBusBuffer(buffer, false, i + 1);
                if (ab.getNumChannels() >= 2) { aux[0] = ab.getWritePointer(0); aux[1] = ab.getWritePointer(1); }
            }
            const float* L = s->ch[i][0].data(); const float* R = s->ch[i][1].data();
            for (int k = 0; k < n; ++k) {
                const double p = start + k * ratio;
                float l = 0, r = 0;
                if (p >= 0 && p < s->n - 1) {
                    const long ip = (long) p; const float f = (float) (p - ip);
                    l = L[ip] + (L[ip + 1] - L[ip]) * f; r = R[ip] + (R[ip + 1] - R[ip]) * f;
                }
                const float gl = gainL[i].getNextValue(), gr = gainR[i].getNextValue();
                l *= gl; r *= gr;
                mo[0][k] += l; mo[1][k] += r;
                if (aux[0]) { aux[0][k] = l; aux[1][k] = r; }
            }
        }
        for (int k = 0; k < n; ++k) {
            const float m = master.getNextValue();
            mo[0][k] *= m; if (mo[1] != mo[0]) mo[1][k] *= m;
            for (int c = 0; c < 2; ++c) { const float v = mo[c][k]; rms[c] += (double) v * v; pk[c] = std::max(pk[c], std::abs(v)); }
        }
        const double newPos = t0 + n / sr;
        if (! hostPlays) {
            posSec = newPos;
            if (t0 * s->sr >= s->n) { playing = false; posSec = 0.0; }
        } else posSec = t0;
    } else {
        for (int i = 0; i < kLanes; ++i) { gainL[i].skip(n); gainR[i].skip(n); }
        master.skip(n);
        if (hostPlays) posSec = hostT;
    }
    // VU: block RMS and peak, read by the UI
    for (int c = 0; c < 2; ++c) {
        vu[c * 2] = (float) std::sqrt(rms[c] / std::max(1, n));
        vu[c * 2 + 1] = pk[c];
    }
}

// ------------------------------------------------------------------ jobs
void WaveStemProcessor::post(JobReq r) {
    { std::lock_guard<std::mutex> lk(jobMutex); queue.push_back(std::move(r)); }
    notify();
}
void WaveStemProcessor::setText(const juce::String& s) { const juce::ScopedLock sl(textLock); statusText = s; }

void WaveStemProcessor::uiLoadFile(const juce::File& f) { cancel = true; JobReq r; r.job = Job::Load; r.file = f; post(std::move(r)); }
void WaveStemProcessor::uiLoadBytes(const juce::String& name, juce::MemoryBlock&& b) {
    cancel = true; JobReq r; r.job = Job::LoadBytes; r.name = name; r.bytes = std::move(b); post(std::move(r));
}
void WaveStemProcessor::uiProcess(const juce::String& m, float ov, float at, float be) {
    { std::lock_guard<std::recursive_mutex> lk(dataMutex); mode = m == "denoise" ? "denoise" : "stems"; overlap = ov; atten = at; beta = be; }
    cancel = false; post({Job::Process});
}
void WaveStemProcessor::uiSetMode(const juce::String& m) {
    std::lock_guard<std::recursive_mutex> lk(dataMutex);
    juce::String nm = m == "denoise" ? "denoise" : "stems";
    if (nm == mode) return;
    mode = nm; hasStems = false; for (auto& s : stems) s.clear(); vocalClean.clear(); analysis.reset(); analysisBase = nullptr;
    useClean = gateOn = false;
    laneCount = mode == "stems" ? 4 : 2;
    post({Job::Resnap});
}
void WaveStemProcessor::uiVocal(bool clean, bool gate, float sens, float prot, float depth) {
    { std::lock_guard<std::recursive_mutex> lk(dataMutex); useClean = clean; gateOn = gate; gateSens = sens; gateProtect = prot; gateDepth = depth; }
    post({Job::Vocal});
}
void WaveStemProcessor::uiCancel() { cancel = true; }
void WaveStemProcessor::uiTransport(const juce::String& cmd, double t) {
    if (cmd == "play") playing = true;
    else if (cmd == "pause") playing = false;
    else if (cmd == "stop") { playing = false; seekTo = 0.0; posSec = 0.0; }
    else if (cmd == "seek") { seekTo = std::max(0.0, t); posSec = std::max(0.0, t); }
}

void WaveStemProcessor::run() {
    while (! threadShouldExit()) {
        JobReq r;
        {
            std::lock_guard<std::mutex> lk(jobMutex);
            if (! queue.empty()) { r = std::move(queue.front()); queue.erase(queue.begin()); }
        }
        if (r.job == Job::None) {
            // free a retired snapshot once the audio thread no longer holds it
            { juce::SpinLock::ScopedLockType sl(snapLock); if (retired && retired.use_count() == 1) retired.reset(); }
            wait(200);
            continue;
        }
        busy = true;
        if (r.job == Job::Load || r.job == Job::LoadBytes) cancel = false;
        switch (r.job) {
            case Job::Load: doLoad(r.file); break;
            case Job::LoadBytes: doLoadBytes(r.name, r.bytes); break;
            case Job::Process: doProcess(); break;
            case Job::Vocal: doVocal(); break;
            case Job::Restore: doRestore(); break;
            case Job::Resnap: publish(); break;
            default: break;
        }
        busy = false;
    }
}

juce::File WaveStemProcessor::dataDir() {
    auto d = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("TripperMusic").getChildFile("WaveStem");
    d.createDirectory(); return d;
}
juce::File WaveStemProcessor::modelDir() {
    juce::Array<juce::File> c;
#if JUCE_MAC
    c.add(juce::File("/Library/Application Support/TripperMusic/WaveStem"));
    c.add(juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("Application Support/TripperMusic/WaveStem"));
#elif JUCE_WINDOWS
    c.add(juce::File::getSpecialLocation(juce::File::commonApplicationDataDirectory).getChildFile("TripperMusic").getChildFile("WaveStem"));
    c.add(juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("WaveStem Data"));
#else
    c.add(juce::File::getSpecialLocation(juce::File::userHomeDirectory).getChildFile(".local/share/TripperMusic/WaveStem"));
#endif
    c.add(dataDir().getChildFile("Models"));
    for (auto& d : c) if (d.getChildFile("htdemucs.onnx").existsAsFile()) return d;
    return c[0];
}
juce::File WaveStemProcessor::sessionDir() const {
    auto d = dataDir().getChildFile("Sessions").getChildFile(sessionId.removeCharacters("{}-"));
    d.createDirectory(); return d;
}

bool WaveStemProcessor::ensureDemucs() {
    if (demucs.isLoaded()) return true;
    demucsState = 1;
    auto dir = modelDir();
#if JUCE_MAC
    auto lib = dir.getChildFile("libonnxruntime.1.16.3.dylib");
#elif JUCE_WINDOWS
    auto lib = dir.getChildFile("onnxruntime.dll");
#else
    auto lib = dir.getChildFile("libonnxruntime.so.1.16.3");
#endif
    auto model = dir.getChildFile("htdemucs.onnx");
    if (! model.existsAsFile() || ! lib.existsAsFile()) {
        demucsState = 3;
        setText("Stem model not found. Install WaveStem with its installer (expected in " + dir.getFullPathName() + ").");
        return false;
    }
    setText("Loading the stem model...");
    auto e = loadOnnxRuntime(lib.getFullPathName().toStdString());
    if (e.empty()) e = demucs.load(model.getFullPathName().toStdString());
    if (! e.empty()) { demucsState = 3; setText(juce::String(e)); return false; }
    demucsState = 2;
    { const juce::ScopedLock sl(textLock); engineText = "Engine: CPU, " + juce::String((int) std::max(1u, std::thread::hardware_concurrency())) + " threads"; }
    return true;
}

bool WaveStemProcessor::setSourceFromReader(juce::AudioFormatReader* rd, const juce::String& name) {
    if (! rd || rd->lengthInSamples <= 0) { setText("Could not decode this file."); return false; }
    const auto len = (int) std::min<juce::int64>(rd->lengthInSamples, (juce::int64) (rd->sampleRate * 60 * 30));
    juce::AudioBuffer<float> b((int) std::max(1u, rd->numChannels), len);
    rd->read(&b, 0, len, 0, true, true);
    Channels src(2);
    for (int c = 0; c < 2; ++c) {
        const float* p = b.getReadPointer(std::min(c, b.getNumChannels() - 1));
        std::vector<float> x(p, p + len);
        src[c] = resample(x, rd->sampleRate, kSR);
    }
    {
        std::lock_guard<std::recursive_mutex> lk(dataMutex);
        source = std::move(src); sourceName = name;
        hasStems = false; for (auto& s : stems) s.clear(); vocalClean.clear(); analysis.reset(); analysisBase = nullptr;
        useClean = gateOn = false; for (auto& r : rendered) r.clear();
        laneCount = mode == "stems" ? 4 : 2;
        sessionId = juce::Uuid().toString();
    }
    playing = false; seekTo = 0.0; posSec = 0.0;
    saveSession();
    publish();
    setText(source[0].size() > kSR * 600 ? "Long file: separation may take a while and use a lot of memory." : "Ready. Press Process.");
    return true;
}

void WaveStemProcessor::doLoad(const juce::File& f) {
    setText("Decoding " + f.getFileName() + "...");
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> rd(fm.createReaderFor(f));
    setSourceFromReader(rd.get(), f.getFileNameWithoutExtension());
}

void WaveStemProcessor::doLoadBytes(const juce::String& name, const juce::MemoryBlock& b) {
    setText("Decoding " + name + "...");
    // keep a copy on disk so the decoder can use its file-based formats (CoreAudio / Media Foundation)
    auto tmp = dataDir().getChildFile("Imports"); tmp.createDirectory();
    auto f = tmp.getChildFile(juce::File::createLegalFileName(name));
    f.replaceWithData(b.getData(), b.getSize());
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> rd(fm.createReaderFor(f));
    setSourceFromReader(rd.get(), f.getFileNameWithoutExtension());
}

void WaveStemProcessor::doProcess() {
    Channels src; juce::String m; float ov, at, be;
    {
        std::lock_guard<std::recursive_mutex> lk(dataMutex);
        if (source.empty()) { setText("Load a file first."); return; }
        src = source; m = mode; ov = overlap; at = atten; be = beta;
    }
    playing = false;
    progress = 0.f;
    cancel = false;
    if (m == "stems") {
        if (! ensureDemucs()) return;
        setText("Separating...");
        std::vector<std::vector<float>> out[Demucs::kSources];
        for (auto& o : out) o.resize(2);
        const float* ch[2] = {src[0].data(), src[1].data()};
        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        auto e = demucs.separate(ch, 2, (int) src[0].size(), ov, out, [this, t0](float f) {
            progress = f;
            const double el = (juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0;
            const double left = f > 0 ? el / f * (1 - f) : 0;
            setText("Separating " + juce::String(juce::roundToInt(f * 100)) + "% · about " + juce::String((int) left / 60) + ":" +
                    juce::String((int) left % 60).paddedLeft('0', 2) + " left");
            return ! cancel.load() && ! threadShouldExit();
        });
        if (! e.empty()) { setText(e == "cancelled" ? "Cancelled." : juce::String(e)); progress = 0.f; return; }
        {
            std::lock_guard<std::recursive_mutex> lk(dataMutex);
            for (int i = 0; i < kLanes; ++i) stems[i] = std::move(out[kDemucsIndex[i]]);
            hasStems = true; laneCount = 4; vocalClean.clear(); analysis.reset(); analysisBase = nullptr; useClean = gateOn = false;
        }
    } else {
        dfState = 1;
        setText("Removing noise...");
        Channels voice;
        auto e = denoise(src, kSR, at, be, voice, [this](float f) { progress = f; setText("Removing noise " + juce::String(juce::roundToInt(f * 100)) + "%"); return ! cancel.load() && ! threadShouldExit(); });
        if (! e.empty()) { dfState = e == "cancelled" ? 2 : 3; setText(e == "cancelled" ? "Cancelled." : juce::String(e)); return; }
        dfState = 2;
        Channels noise = src;
        for (int c = 0; c < 2; ++c) for (size_t i = 0; i < noise[c].size(); ++i) noise[c][i] -= voice[c][i];
        std::lock_guard<std::recursive_mutex> lk(dataMutex);
        stems[0] = std::move(voice); stems[1] = std::move(noise); stems[2].clear(); stems[3].clear();
        hasStems = true; laneCount = 2; useClean = gateOn = false;
    }
    progress = 1.f;
    renderLanes();
    publish();
    saveSession();
    setText("Done. Use Level, Pan, Mute and Solo to rebalance, then export or drag a lane into your DAW.");
}

void WaveStemProcessor::doVocal() {
    bool needClean = false, needAn = false;
    {
        std::lock_guard<std::recursive_mutex> lk(dataMutex);
        if (! hasStems || mode != "stems") return;
        needClean = useClean && vocalClean.empty();
    }
    if (needClean) {
        dfState = 1;
        setText("Cleaning vocals...");
        Channels v; { std::lock_guard<std::recursive_mutex> lk(dataMutex); v = stems[0]; }
        Channels out;
        auto e = denoise(v, kSR, 100.f, 0.f, out, [this](float f) { progress = f; setText("Cleaning vocals " + juce::String(juce::roundToInt(f * 100)) + "%"); return ! threadShouldExit(); });
        if (! e.empty()) { dfState = 3; setText(juce::String(e)); return; }
        dfState = 2;
        std::lock_guard<std::recursive_mutex> lk(dataMutex);
        vocalClean = std::move(out);
        saveSession();
    }
    {
        std::lock_guard<std::recursive_mutex> lk(dataMutex);
        const Channels* base = (useClean && ! vocalClean.empty()) ? &vocalClean : &stems[0];
        needAn = gateOn && (! analysis || analysisBase != base);
    }
    if (needAn) {
        setText("Analysing the vocal track...");
        Channels v, acc;
        const Channels* base;
        {
            std::lock_guard<std::recursive_mutex> lk(dataMutex);
            base = (useClean && ! vocalClean.empty()) ? &vocalClean : &stems[0];
            v = *base;
            acc = stems[1];
            for (int i = 2; i < 4; ++i) for (int c = 0; c < 2; ++c) for (size_t k = 0; k < acc[c].size() && k < stems[i][c].size(); ++k) acc[c][k] += stems[i][c][k];
        }
        auto an = std::make_unique<VoiceAnalysis>(analyseVoice(v, acc, [this](float f) { progress = f; return ! threadShouldExit(); }));
        std::lock_guard<std::recursive_mutex> lk(dataMutex);
        analysis = std::move(an); analysisBase = base;
    }
    renderLanes();
    publish();
    std::lock_guard<std::recursive_mutex> lk(dataMutex);
    if (gateOn && analysis) {
        auto pct = [&](int x) { return juce::String(juce::roundToInt(100.0 * x / std::max(1, analysis->nf))) + "%"; };
        setText("Clean artifacts: removed " + pct(decision.removed) + " of the vocal track (instrument leakage " + pct(decision.leak) +
                ", other noises " + pct(decision.other) + ", quiet residue " + pct(decision.removed - decision.leak - decision.other) + "). Removed sound went to Other.");
    } else setText(useClean ? "Vocals cleaned. Toggle Denoise to compare." : "Vocals: original stem.");
}

void WaveStemProcessor::renderLanes() {
    std::lock_guard<std::recursive_mutex> lk(dataMutex);
    for (int i = 0; i < kLanes; ++i) rendered[i] = stems[i];
    decision = VoiceDecision();
    if (mode == "stems" && hasStems) {
        rendered[0] = (useClean && ! vocalClean.empty()) ? vocalClean : stems[0];
        if (gateOn && analysis) {
            decision = decideVoice(*analysis, gateSens, gateProtect);
            applyVoiceDecision(*analysis, decision, gateDepth, kSR, rendered[0], &rendered[3]);
        }
    }
}

void WaveStemProcessor::publish() {
    // audio snapshot at the host rate
    auto s = std::make_shared<Snapshot>();
    juce::Array<juce::var> lanes;
    {
        std::lock_guard<std::recursive_mutex> lk(dataMutex);
        const double sr = hostRate.load();
        s->sr = sr;
        s->count = hasStems ? laneCount : 0;
        for (int i = 0; i < s->count; ++i) {
            if (rendered[i].empty()) { s->count = i; break; }
            for (int c = 0; c < 2; ++c) s->ch[i].push_back(std::abs(sr - kSR) < 0.5 ? rendered[i][c] : resample(rendered[i][c], kSR, sr));
            s->n = (int) s->ch[i][0].size();
        }
        // waveform columns + Clean artifacts overlay for the UI
        for (int i = 0; i < laneCount; ++i) {
            auto* o = new juce::DynamicObject();
            o->setProperty("name", laneName(i));
            if (hasStems && ! rendered[i].empty()) {
                const auto& a = rendered[i][0]; const auto& b = rendered[i][1];
                const size_t n = a.size();
                juce::Array<juce::var> mx, mn;
                for (int x = 0; x < kCols; ++x) {
                    size_t s0 = n * x / kCols, s1 = std::max(s0 + 1, n * (x + 1) / kCols);
                    float hi = 0, lo = 0;
                    for (size_t k = s0; k < s1 && k < n; ++k) { const float v = (a[k] + b[k]) * 0.5f; hi = std::max(hi, v); lo = std::min(lo, v); }
                    mx.add(juce::roundToInt(hi * 10000) / 10000.0); mn.add(juce::roundToInt(lo * 10000) / 10000.0);
                }
                o->setProperty("max", mx); o->setProperty("min", mn);
                if (i == 0 && mode == "stems" && gateOn && analysis && ! decision.keep.empty()) {
                    juce::String ov; const int nf = analysis->nf;
                    for (int x = 0; x < kCols; ++x) {
                        int f0 = (int) ((long) x * nf / kCols), f1 = std::max(f0 + 1, (int) ((long) (x + 1) * nf / kCols)), rm = 0, lkc = 0;
                        for (int f = f0; f < f1 && f < nf; ++f) if (! decision.keep[(size_t) f]) { ++rm; if (decision.why[(size_t) f] == 3) ++lkc; }
                        ov << (rm * 2 >= f1 - f0 ? (lkc * 2 >= rm ? "2" : "1") : "0");
                    }
                    o->setProperty("overlay", ov);
                }
            }
            lanes.add(juce::var(o));
        }
        auto* info = new juce::DynamicObject();
        info->setProperty("lanes", lanes);
        info->setProperty("mode", mode);
        info->setProperty("hasStems", hasStems);
        info->setProperty("useClean", useClean);
        info->setProperty("gateOn", gateOn);
        info->setProperty("hasClean", ! vocalClean.empty());
        info->setProperty("name", sourceName);
        info->setProperty("dur", source.empty() ? 0.0 : source[0].size() / kSR);
        lanesInfo = juce::var(info);
    }
    {
        juce::SpinLock::ScopedLockType sl(snapLock);
        retired = snap;
        snap = s;
    }
    ++lanesVersion;
}

juce::String WaveStemProcessor::laneName(int i) const { return mode == "stems" ? kStemNames[i] : (i < 2 ? kDnNames[i] : ""); }

// ------------------------------------------------------------------ status / UI info
WaveStemProcessor::Status WaveStemProcessor::getStatus() const {
    Status s;
    s.busy = busy.load();
    s.progress = progress.load();
    s.playing = playing.load() || hostPlayingFlag.load();
    s.hostPlaying = hostPlayingFlag.load();
    s.pos = posSec.load();
    for (int i = 0; i < 4; ++i) s.vu[i] = vu[i].load();
    s.lanesVersion = lanesVersion.load();
    s.demucsState = demucsState.load(); s.dfState = dfState.load();
    { const juce::ScopedLock sl(textLock); s.text = statusText; s.engine = engineText; }
    {
        std::lock_guard<std::recursive_mutex> lk(dataMutex);
        s.hasSource = ! source.empty(); s.hasStems = hasStems; s.dur = source.empty() ? 0 : source[0].size() / kSR;
        s.mode = mode; s.laneCount = laneCount;
    }
    return s;
}
juce::var WaveStemProcessor::getLanesInfo() const { std::lock_guard<std::recursive_mutex> lk(dataMutex); return lanesInfo; }
juce::var WaveStemProcessor::getRestoreInfo() const {
    std::lock_guard<std::recursive_mutex> lk(dataMutex);
    auto* o = new juce::DynamicObject();
    o->setProperty("mode", mode); o->setProperty("overlap", overlap); o->setProperty("atten", atten); o->setProperty("beta", beta);
    o->setProperty("useClean", useClean); o->setProperty("gateOn", gateOn);
    o->setProperty("sens", gateSens); o->setProperty("protect", gateProtect); o->setProperty("depth", gateDepth);
    o->setProperty("ui", uiSettings);
    return juce::var(o);
}
void WaveStemProcessor::setUiSettings(const juce::var& v) { std::lock_guard<std::recursive_mutex> lk(dataMutex); uiSettings = v; }

// ------------------------------------------------------------------ files
bool WaveStemProcessor::writeFlac(const juce::File& f, const Channels& c) {
    if (c.empty()) return false;
    f.deleteFile();
    juce::FlacAudioFormat fmt;
    std::unique_ptr<juce::OutputStream> os(f.createOutputStream());
    if (! os) return false;
    std::unique_ptr<juce::AudioFormatWriter> w(fmt.createWriterFor(os.get(), kSR, (unsigned) c.size(), 24, {}, 0));
    if (! w) return false;
    os.release();
    const float* p[2] = {c[0].data(), c[c.size() > 1 ? 1 : 0].data()};
    return w->writeFromFloatArrays(p, (int) c.size(), (int) c[0].size());
}
bool WaveStemProcessor::writeWav24(const juce::File& f, const Channels& c) {
    if (c.empty()) return false;
    f.deleteFile();
    juce::WavAudioFormat fmt;
    std::unique_ptr<juce::OutputStream> os(f.createOutputStream());
    if (! os) return false;
    std::unique_ptr<juce::AudioFormatWriter> w(fmt.createWriterFor(os.get(), kSR, (unsigned) c.size(), 24, {}, 0));
    if (! w) return false;
    os.release();
    const float* p[2] = {c[0].data(), c[c.size() > 1 ? 1 : 0].data()};
    return w->writeFromFloatArrays(p, (int) c.size(), (int) c[0].size());
}
bool WaveStemProcessor::readAudio(const juce::File& f, Channels& c) {
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> rd(fm.createReaderFor(f));
    if (! rd) return false;
    const int n = (int) rd->lengthInSamples;
    juce::AudioBuffer<float> b((int) rd->numChannels, n);
    rd->read(&b, 0, n, 0, true, true);
    c.assign(2, {});
    for (int k = 0; k < 2; ++k) { const float* p = b.getReadPointer(std::min(k, b.getNumChannels() - 1)); c[k].assign(p, p + n); }
    return true;
}

void WaveStemProcessor::saveSession() {
    std::lock_guard<std::recursive_mutex> lk(dataMutex);
    if (source.empty()) return;
    auto d = sessionDir();
    if (! d.getChildFile("source.flac").existsAsFile()) writeFlac(d.getChildFile("source.flac"), source);
    for (int i = 0; i < kLanes; ++i) {
        auto f = d.getChildFile("lane" + juce::String(i) + ".flac");
        if (hasStems && ! stems[i].empty()) writeFlac(f, stems[i]); else f.deleteFile();
    }
    auto fc = d.getChildFile("vocal_clean.flac");
    if (! vocalClean.empty()) { if (! fc.existsAsFile()) writeFlac(fc, vocalClean); } else fc.deleteFile();
}

void WaveStemProcessor::doRestore() {
    auto d = sessionDir();
    Channels src;
    if (! readAudio(d.getChildFile("source.flac"), src)) { setText("Drop a file to begin. Everything runs on this computer."); publish(); return; }
    setText("Restoring the session...");
    Channels st[kLanes], vc;
    bool has = true; int cnt;
    { std::lock_guard<std::recursive_mutex> lk(dataMutex); cnt = mode == "stems" ? 4 : 2; }
    for (int i = 0; i < cnt; ++i) has = has && readAudio(d.getChildFile("lane" + juce::String(i) + ".flac"), st[i]);
    readAudio(d.getChildFile("vocal_clean.flac"), vc);
    bool needVocal = false;
    {
        std::lock_guard<std::recursive_mutex> lk(dataMutex);
        source = std::move(src);
        for (int i = 0; i < kLanes; ++i) stems[i] = has ? std::move(st[i]) : Channels();
        hasStems = has; laneCount = cnt; vocalClean = std::move(vc);
        if (vocalClean.empty()) useClean = false;
        needVocal = has && mode == "stems" && gateOn;
    }
    if (needVocal) doVocal(); else { renderLanes(); publish(); }
    setText(has ? "Session restored." : "Ready. Press Process.");
}

wavestem::Channels WaveStemProcessor::mixDown() {
    std::lock_guard<std::recursive_mutex> lk(dataMutex);
    if (rendered[0].empty()) return {};
    const size_t n = rendered[0][0].size();
    Channels m(2, std::vector<float>(n, 0.f));
    bool anySolo = false;
    for (int i = 0; i < laneCount; ++i) anySolo = anySolo || pSolo[i]->load() > 0.5f;
    const float mv = pMaster->load(), mg = mv > -59.95f ? juce::Decibels::decibelsToGain(mv) : 0.f;
    for (int i = 0; i < laneCount; ++i) {
        if (rendered[i].empty()) continue;
        const bool on = pMute[i]->load() < 0.5f && (! anySolo || pSolo[i]->load() > 0.5f);
        const float lv = pLevel[i]->load(), g = (on && lv > -59.95f) ? juce::Decibels::decibelsToGain(lv) : 0.f, pn = pPan[i]->load();
        const float gl = g * (pn > 0 ? 1 - pn : 1.f) * mg, gr = g * (pn < 0 ? 1 + pn : 1.f) * mg;
        for (size_t k = 0; k < n && k < rendered[i][0].size(); ++k) { m[0][k] += rendered[i][0][k] * gl; m[1][k] += rendered[i][1][k] * gr; }
    }
    return m;
}

juce::Array<juce::File> WaveStemProcessor::exportTo(const juce::File& dir, const juce::String& what, int lane) {
    juce::Array<juce::File> out;
    dir.createDirectory();
    std::lock_guard<std::recursive_mutex> lk(dataMutex);
    if (! hasStems) return out;
    auto base = juce::File::createLegalFileName(sourceName.isEmpty() ? juce::String("WaveStem") : sourceName);
    auto laneFile = [&](int i) {
        juce::String suffix = (i == 0 && mode == "stems") ? juce::String(useClean ? " (clean)" : "") + (gateOn ? " (artifacts cleaned)" : "") : juce::String();
        auto f = dir.getChildFile(base + " - " + laneName(i) + suffix + ".wav");
        if (writeWav24(f, rendered[i])) out.add(f);
    };
    if (what == "lane" && lane >= 0 && lane < laneCount) laneFile(lane);
    if (what == "all") for (int i = 0; i < laneCount; ++i) laneFile(i);
    if (what == "mix" || what == "all") { auto f = dir.getChildFile(base + " - Mix.wav"); if (writeWav24(f, mixDown())) out.add(f); }
    return out;
}

juce::File WaveStemProcessor::laneFileForDrag(int lane) {
    auto d = sessionDir().getChildFile("Drag");
    d.deleteRecursively(); d.createDirectory();
    auto files = exportTo(d, "lane", lane);
    return files.isEmpty() ? juce::File() : files[0];
}

// ------------------------------------------------------------------ state
void WaveStemProcessor::getStateInformation(juce::MemoryBlock& dest) {
    auto state = apvts.copyState();
    std::unique_ptr<juce::XmlElement> x(state.createXml());
    {
        std::lock_guard<std::recursive_mutex> lk(dataMutex);
        x->setAttribute("session", sessionId);
        x->setAttribute("mode", mode);
        x->setAttribute("name", sourceName);
        x->setAttribute("overlap", overlap); x->setAttribute("atten", atten); x->setAttribute("beta", beta);
        x->setAttribute("useClean", useClean); x->setAttribute("gateOn", gateOn);
        x->setAttribute("sens", gateSens); x->setAttribute("protect", gateProtect); x->setAttribute("depth", gateDepth);
        x->setAttribute("ui", juce::JSON::toString(uiSettings, true));
    }
    x->setAttribute("scale", uiScaleIndex.load());
    copyXmlToBinary(*x, dest);
}

void WaveStemProcessor::setStateInformation(const void* data, int size) {
    std::unique_ptr<juce::XmlElement> x(getXmlFromBinary(data, size));
    if (! x || ! x->hasTagName(apvts.state.getType())) return;
    apvts.replaceState(juce::ValueTree::fromXml(*x));
    {
        std::lock_guard<std::recursive_mutex> lk(dataMutex);
        sessionId = x->getStringAttribute("session", sessionId);
        mode = x->getStringAttribute("mode", "stems") == "denoise" ? "denoise" : "stems";
        sourceName = x->getStringAttribute("name");
        overlap = (float) x->getDoubleAttribute("overlap", 0.25); atten = (float) x->getDoubleAttribute("atten", 100); beta = (float) x->getDoubleAttribute("beta", 0);
        useClean = x->getBoolAttribute("useClean"); gateOn = x->getBoolAttribute("gateOn");
        gateSens = (float) x->getDoubleAttribute("sens", 0.5); gateProtect = (float) x->getDoubleAttribute("protect", 200); gateDepth = (float) x->getDoubleAttribute("depth", 60);
        uiSettings = juce::JSON::parse(x->getStringAttribute("ui", "{}"));
        laneCount = mode == "stems" ? 4 : 2;
    }
    uiScaleIndex = x->getIntAttribute("scale", 0);
    post({Job::Restore});
}

juce::AudioProcessorEditor* WaveStemProcessor::createEditor() {
#ifndef WAVESTEM_NO_EDITOR
    return new WaveStemEditor(*this);
#else
    return nullptr;
#endif
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new WaveStemProcessor(); }
