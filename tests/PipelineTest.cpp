// End-to-end test of the plugin processor without a DAW:
//   PipelineTest <song.wav> <voice.wav>
// load -> separate -> play (host rate 48 kHz) -> mute/solo -> Clean artifacts -> export -> state restore -> denoise mode.
// The models must be installed where WaveStemProcessor::modelDir() looks.
#include "plugin/PluginProcessor.h"
#include <cstdio>

static int failures = 0;
#define CHECK(c, msg) do { if (c) std::printf("  ok    %s\n", msg); else { std::printf("  FAIL  %s\n", msg); ++failures; } } while (0)

static bool waitIdle(WaveStemProcessor& p, double seconds, bool needStems) {
    const auto t0 = juce::Time::getMillisecondCounterHiRes();
    juce::Thread::sleep(300);
    while ((juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0 < seconds) {
        auto s = p.getStatus();
        if (! s.busy && (! needStems || s.hasStems)) return true;
        juce::Thread::sleep(100);
    }
    return false;
}

static double render(WaveStemProcessor& p, double seconds, juce::AudioBuffer<float>& last) {
    const int bs = 512, n = (int) (48000 * seconds) / bs;
    juce::AudioBuffer<float> buf(p.getTotalNumOutputChannels(), bs);
    juce::MidiBuffer midi;
    double e = 0; bool finite = true;
    for (int b = 0; b < n; ++b) {
        p.processBlock(buf, midi);
        for (int c = 0; c < 2; ++c) for (int i = 0; i < bs; ++i) { float v = buf.getSample(c, i); finite = finite && std::isfinite(v); e += (double) v * v; }
    }
    last.makeCopyOf(buf);
    return finite ? std::sqrt(e / (2.0 * n * bs)) : -1;
}

static void setParam(WaveStemProcessor& p, const juce::String& id, float v) {
    auto* rp = dynamic_cast<juce::RangedAudioParameter*>(p.apvts.getParameter(id));
    rp->setValueNotifyingHost(rp->convertTo0to1(v));
}

int main(int argc, char** argv) {
    if (argc < 3) { std::printf("usage: PipelineTest song.wav voice.wav\n"); return 2; }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    juce::ScopedJuceInitialiser_GUI init;
    juce::MemoryBlock state;
    {
        std::unique_ptr<WaveStemProcessor> p(dynamic_cast<WaveStemProcessor*>(createPluginFilter()));
        p->setPlayConfigDetails(0, 2, 48000, 512);
        p->prepareToPlay(48000, 512);
        std::printf("load\n");
        p->uiLoadFile(juce::File(argv[1]));
        CHECK(waitIdle(*p, 60, false) && p->getStatus().hasSource, "file decoded");
        std::printf("separate\n");
        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        p->uiProcess("stems", 0.25f, 100.f, 0.f);
        bool ok = waitIdle(*p, 900, true);
        std::printf("  %s (%.1f s)\n", p->getStatus().text.toRawUTF8(), (juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0);
        CHECK(ok, "4 stems produced");
        auto info = p->getLanesInfo();
        CHECK(info["lanes"].size() == 4 && info["lanes"][0]["max"].size() == WaveStemProcessor::kCols, "waveforms for the UI");
        juce::Thread::sleep(500);
        juce::AudioBuffer<float> last;
        p->uiTransport("play", 0);
        double all = render(*p, 3.0, last);
        CHECK(all > 1e-3, "playback is audible and finite (all lanes)");
        for (int i = 1; i < 4; ++i) setParam(*p, "mute" + juce::String(i), 1.f);
        p->uiTransport("seek", 0);
        double voc = render(*p, 3.0, last);
        CHECK(voc >= 0 && voc < all * 0.95, "muting drums/bass/other lowers the output");
        setParam(*p, "solo2", 1.f); setParam(*p, "mute2", 0.f);
        p->uiTransport("seek", 0);
        double bass = render(*p, 3.0, last);
        CHECK(bass > 1e-4 && std::abs(bass - voc) > 1e-4, "solo bass is different from vocals only");
        for (int i = 0; i < 4; ++i) { setParam(*p, "mute" + juce::String(i), 0.f); setParam(*p, "solo" + juce::String(i), 0.f); }
        std::printf("clean artifacts\n");
        p->uiVocal(false, true, 0.5f, 200.f, 60.f);
        waitIdle(*p, 120, true);
        std::printf("  %s\n", p->getStatus().text.toRawUTF8());
        CHECK(p->getStatus().text.startsWith("Clean artifacts"), "Clean artifacts ran");
        std::printf("export\n");
        auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("WaveStemTest");
        dir.deleteRecursively();
        auto files = p->exportTo(dir, "all", -1);
        CHECK(files.size() == 5, "export all writes 4 stems + mix");
        for (auto& f : files) std::printf("        %s  %lld bytes\n", f.getFileName().toRawUTF8(), (long long) f.getSize());
        p->getStateInformation(state);
    }
    {
        std::printf("restore\n");
        std::unique_ptr<WaveStemProcessor> p(dynamic_cast<WaveStemProcessor*>(createPluginFilter()));
        p->setPlayConfigDetails(0, 2, 44100, 512);
        p->prepareToPlay(44100, 512);
        p->setStateInformation(state.getData(), (int) state.getSize());
        CHECK(waitIdle(*p, 120, true), "session restored with its stems");
        CHECK(p->getRestoreInfo()["gateOn"], "Clean artifacts setting restored");
        juce::AudioBuffer<float> last;
        p->uiTransport("play", 0);
        juce::Thread::sleep(500);
        CHECK(render(*p, 2.0, last) > 1e-3, "restored project plays without the editor");
    }
    {
        std::printf("denoise mode\n");
        std::unique_ptr<WaveStemProcessor> p(dynamic_cast<WaveStemProcessor*>(createPluginFilter()));
        p->setPlayConfigDetails(0, 2, 48000, 512);
        p->prepareToPlay(48000, 512);
        p->uiSetMode("denoise");
        p->uiLoadFile(juce::File(argv[2]));
        waitIdle(*p, 60, false);
        p->uiProcess("denoise", 0.25f, 100.f, 0.f);
        CHECK(waitIdle(*p, 300, true), "voice + noise produced");
        CHECK(p->getLanesInfo()["lanes"].size() == 2, "two lanes in denoise mode");
    }
    std::printf(failures ? "\n%d FAILED\n" : "\nALL PASSED\n", failures);
    return failures ? 1 : 0;
}
