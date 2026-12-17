#include "PluginEditor.h"
#include "BinaryData.h"

static const float SCALES[3] = {1.0f, 0.85f, 0.7f};

WaveStemEditor::WaveStemEditor(WaveStemProcessor& p) : AudioProcessorEditor(p), proc(p) {
    using Opt = juce::WebBrowserComponent::Options;
    auto opts = Opt{}
        .withNativeIntegrationEnabled()
        .withKeepPageLoadedWhenBrowserIsHidden()
        .withResourceProvider([this](const juce::String& url) { return getResource(url); });
#if JUCE_WINDOWS
    opts = opts.withBackend(Opt::Backend::webview2)
               .withWinWebView2Options(Opt::WinWebView2{}.withUserDataFolder(juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("WaveStem_WebView2")));
#endif
    const char* events[] = {"hello", "uiError", "openFile", "fileBegin", "fileChunk", "fileEnd", "process", "mode", "vocal",
                            "transport", "cancel", "param", "export", "dragLane", "uiScale", "settings", "reveal"};
    for (auto* e : events) {
        juce::String id(e);
        opts = opts.withEventListener(id, [this, id](const juce::var& v) { handle(id, v); });
    }
    web = std::make_unique<juce::WebBrowserComponent>(opts);
    addAndMakeVisible(*web);

    int idx = juce::jlimit(0, 2, proc.uiScaleIndex.load());
    if (auto* d = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()) {
        auto area = d->userArea;
        while (idx < 2 && (baseW * SCALES[idx] > area.getWidth() || baseH * SCALES[idx] > area.getHeight() - 60)) ++idx;
    }
    proc.uiScaleIndex = idx;
    setSize((int) (baseW * SCALES[idx]), (int) (baseH * SCALES[idx]));
    web->goToURL(juce::WebBrowserComponent::getResourceProviderRoot());
    startTimerHz(30);
}

WaveStemEditor::~WaveStemEditor() { stopTimer(); }
void WaveStemEditor::resized() { if (web) web->setBounds(getLocalBounds()); }

std::optional<juce::WebBrowserComponent::Resource> WaveStemEditor::getResource(const juce::String& url) {
    auto path = url.fromFirstOccurrenceOf(juce::WebBrowserComponent::getResourceProviderRoot(), false, false);
    if (path.isEmpty() || path == "/" || path == "index.html" || path == "/index.html") {
        std::vector<std::byte> data((size_t) BinaryData::index_htmlSize);
        std::memcpy(data.data(), BinaryData::index_html, data.size());
        return juce::WebBrowserComponent::Resource{std::move(data), "text/html; charset=utf-8"};
    }
    return std::nullopt;
}

void WaveStemEditor::emit(const juce::String& id, const juce::var& obj) { if (web) web->emitEventIfBrowserIsVisible(id, obj); }

void WaveStemEditor::sendParams(bool onlyChanged) {
    auto* o = new juce::DynamicObject(); int n = 0;
    for (auto* prm : proc.getParameters()) {
        auto* rp = dynamic_cast<juce::RangedAudioParameter*>(prm); if (! rp) continue;
        float v = rp->convertFrom0to1(rp->getValue());
        auto id = rp->getParameterID();
        auto it = lastSent.find(id);
        if (onlyChanged && it != lastSent.end() && std::abs(it->second - v) < 1e-4f) continue;
        lastSent[id] = v; o->setProperty(id, v); ++n;
    }
    if (n > 0 || ! onlyChanged) emit("params", juce::var(o)); else delete o;
}

void WaveStemEditor::timerCallback() {
    ++tick;
    if (! uiReady) return;
    auto s = proc.getStatus();
    auto* o = new juce::DynamicObject();
    o->setProperty("busy", s.busy); o->setProperty("prog", s.progress); o->setProperty("playing", s.playing); o->setProperty("host", s.hostPlaying);
    o->setProperty("pos", s.pos); o->setProperty("dur", s.dur); o->setProperty("text", s.text); o->setProperty("engine", s.engine);
    o->setProperty("src", s.hasSource); o->setProperty("stems", s.hasStems); o->setProperty("mode", s.mode);
    o->setProperty("dm", s.demucsState); o->setProperty("df", s.dfState);
    juce::Array<juce::var> vu; for (float v : s.vu) vu.add(v); o->setProperty("vu", vu);
    emit("st", juce::var(o));
    if (s.lanesVersion != lastLanes) { lastLanes = s.lanesVersion; emit("lanes", proc.getLanesInfo()); }
    if (tick % 3 == 0) sendParams(true);
}

void WaveStemEditor::doExport(const juce::String& what, int lane) {
    auto start = WaveStemProcessor::dataDir().getChildFile("Exports");
    start.createDirectory();
    chooser = std::make_unique<juce::FileChooser>("Choose a folder for the WAV files", start);
    chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
        [this, what, lane](const juce::FileChooser& fc) {
            auto dir = fc.getResult();
            if (dir == juce::File()) return;
            auto files = proc.exportTo(dir, what, lane);
            auto* o = new juce::DynamicObject();
            o->setProperty("ok", ! files.isEmpty());
            o->setProperty("text", files.isEmpty() ? juce::String("Export failed.")
                                                   : "Exported " + juce::String(files.size()) + " file" + (files.size() > 1 ? "s" : "") + " to " + dir.getFullPathName());
            emit("exported", juce::var(o));
            if (! files.isEmpty()) files[0].revealToUser();
        });
}

void WaveStemEditor::handle(const juce::String& id, const juce::var& v) {
    if (id == "hello") {
        auto* o = new juce::DynamicObject();
        o->setProperty("state", proc.getRestoreInfo());
        o->setProperty("scale", proc.uiScaleIndex.load());
        o->setProperty("version", JucePlugin_VersionString);
        emit("restore", juce::var(o));
        uiReady = true; lastSent.clear(); lastLanes = -1; sendParams(false);
    }
    else if (id == "uiError")
        WaveStemProcessor::dataDir().getChildFile("ui-errors.txt").appendText(juce::Time::getCurrentTime().toString(true, true) + "  " + v["msg"].toString() + "\n");
    else if (id == "openFile") {
        chooser = std::make_unique<juce::FileChooser>("Open a song or a recording", juce::File::getSpecialLocation(juce::File::userMusicDirectory),
                                                      "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.ogg;*.m4a;*.aac;*.caf;*.mp4;*.mov");
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                             [this](const juce::FileChooser& fc) { auto f = fc.getResult(); if (f.existsAsFile()) proc.uiLoadFile(f); });
    }
    else if (id == "fileBegin") { upName = v["name"].toString(); upData.reset(); }
    else if (id == "fileChunk") { juce::MemoryOutputStream mo(upData, true); juce::Base64::convertFromBase64(mo, v["b64"].toString()); }
    else if (id == "fileEnd") { if (upData.getSize() > 0) proc.uiLoadBytes(upName, std::move(upData)); upData.reset(); }
    else if (id == "process") proc.uiProcess(v["mode"].toString(), (float) (double) v["overlap"], (float) (double) v["atten"], (float) (double) v["beta"]);
    else if (id == "mode") proc.uiSetMode(v["mode"].toString());
    else if (id == "vocal") proc.uiVocal((bool) v["clean"], (bool) v["gate"], (float) (double) v["sens"], (float) (double) v["protect"], (float) (double) v["depth"]);
    else if (id == "transport") proc.uiTransport(v["cmd"].toString(), (double) v["t"]);
    else if (id == "cancel") proc.uiCancel();
    else if (id == "param") {
        auto pid = v["id"].toString();
        if (auto* rp = dynamic_cast<juce::RangedAudioParameter*>(proc.apvts.getParameter(pid))) {
            const float val = (float) (double) v["v"];
            rp->beginChangeGesture(); rp->setValueNotifyingHost(rp->convertTo0to1(val)); rp->endChangeGesture();
            lastSent[pid] = val;
        }
    }
    else if (id == "export") doExport(v["what"].toString(), (int) v["lane"]);
    else if (id == "dragLane") {
        auto f = proc.laneFileForDrag((int) v["lane"]);
        if (f.existsAsFile()) juce::DragAndDropContainer::performExternalDragDropOfFiles({f.getFullPathName()}, false, this);
    }
    else if (id == "uiScale") {
        int i = juce::jlimit(0, 2, (int) v["i"]);
        proc.uiScaleIndex = i;
        setSize((int) (baseW * SCALES[i]), (int) (baseH * SCALES[i]));
    }
    else if (id == "settings") proc.setUiSettings(v);
    else if (id == "reveal") WaveStemProcessor::dataDir().getChildFile("Exports").revealToUser();
}
