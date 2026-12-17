#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include "../engine/Demucs.h"
#include "../engine/Dsp.h"

// WaveStem plugin: separates a song into 4 stems (or a voice recording into voice + noise) with
// native models, plays the result in sync with the host, and exports WAV files.
class WaveStemProcessor : public juce::AudioProcessor, private juce::Thread, private juce::AsyncUpdater {
public:
    static constexpr int kLanes = 4;
    static constexpr int kCols = 2048;                  // waveform columns sent to the UI
    static constexpr double kSR = 44100.0;              // engine sample rate

    WaveStemProcessor();
    ~WaveStemProcessor() override;

    // AudioProcessor
    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout&) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Default"; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock&) override;
    void setStateInformation(const void*, int) override;

    juce::AudioProcessorValueTreeState apvts;

    // ---- requests from the UI (message thread)
    void uiLoadFile(const juce::File& f);                           // decode and set as source
    void uiLoadBytes(const juce::String& name, juce::MemoryBlock&& bytes);
    void uiProcess(const juce::String& mode, float overlap, float atten, float beta);
    void uiSetMode(const juce::String& mode);
    void uiVocal(bool clean, bool gate, float sens, float protectMs, float depthDb);
    void uiTransport(const juce::String& cmd, double t);
    void uiCancel();
    // export: what = "lane" (index), "mix", "all"; writes into dir. Returns written files.
    juce::Array<juce::File> exportTo(const juce::File& dir, const juce::String& what, int lane);
    juce::File laneFileForDrag(int lane);

    struct Status {
        bool busy = false, hasSource = false, hasStems = false, playing = false, hostPlaying = false;
        float progress = 0.f, vu[4] = {0, 0, 0, 0};
        double pos = 0, dur = 0;
        int lanesVersion = 0, laneCount = 0;
        juce::String text, engine, mode;
        int demucsState = 0, dfState = 0;                           // 0 idle, 1 busy, 2 ready, 3 error
    };
    Status getStatus() const;
    juce::var getLanesInfo() const;                                 // peaks + overlay for the UI
    juce::var getRestoreInfo() const;                               // UI settings saved with the project
    void setUiSettings(const juce::var& v);
    std::atomic<int> uiScaleIndex{0};

    static juce::File dataDir();
    static juce::File modelDir();

private:
    // ---- shared data (worker + message thread), guarded by dataMutex
    mutable std::recursive_mutex dataMutex;
    wavestem::Channels source;                                      // 44.1 kHz stereo
    juce::String sourceName, mode = "stems", sessionId;
    wavestem::Channels stems[kLanes], vocalClean;                   // raw model results (UI lane order)
    bool hasStems = false, useClean = false, gateOn = false;
    float gateSens = 0.5f, gateProtect = 200.f, gateDepth = 60.f, overlap = 0.25f, atten = 100.f, beta = 0.f;
    std::unique_ptr<wavestem::VoiceAnalysis> analysis;
    const wavestem::Channels* analysisBase = nullptr;
    wavestem::VoiceDecision decision;
    wavestem::Channels rendered[kLanes];                            // what plays (44.1 kHz)
    int laneCount = 4;
    juce::var lanesInfo, uiSettings;
    std::atomic<int> lanesVersion{0};

    // ---- audio-thread snapshot
    struct Snapshot {
        double sr = kSR;
        int count = 0, n = 0;
        std::vector<std::vector<float>> ch[kLanes];                 // at sr
    };
    juce::SpinLock snapLock;
    std::shared_ptr<Snapshot> snap, retired;
    std::atomic<double> hostRate{44100.0};
    std::atomic<bool> playing{false}, hostPlayingFlag{false};
    std::atomic<double> posSec{0.0}, seekTo{-1.0};
    std::atomic<float> vu[4];
    juce::LinearSmoothedValue<float> gainL[kLanes], gainR[kLanes], master;
    std::atomic<float>* pLevel[kLanes]; std::atomic<float>* pPan[kLanes];
    std::atomic<float>* pMute[kLanes]; std::atomic<float>* pSolo[kLanes];
    std::atomic<float>* pMaster = nullptr;

    // ---- jobs
    enum class Job { None, Load, LoadBytes, Process, Vocal, Restore, Resnap };
    std::mutex jobMutex;
    struct JobReq { Job job = Job::None; juce::File file; juce::MemoryBlock bytes; juce::String name; };
    std::vector<JobReq> queue;
    std::atomic<bool> cancel{false}, busy{false};
    std::atomic<float> progress{0.f};
    mutable juce::CriticalSection textLock;
    juce::String statusText = "Drop a file to begin. Everything runs on this computer.", engineText = "Engine idle";
    std::atomic<int> demucsState{0}, dfState{0};
    wavestem::Demucs demucs;

    void run() override;                                            // worker thread
    void handleAsyncUpdate() override {}
    void post(JobReq r);
    void setText(const juce::String& s);
    bool ensureDemucs();
    void doLoad(const juce::File& f);
    void doLoadBytes(const juce::String& name, const juce::MemoryBlock& b);
    bool setSourceFromReader(juce::AudioFormatReader* rd, const juce::String& name);
    void doProcess();
    void doVocal();
    void doRestore();
    void renderLanes();                                             // rendered[] from stems + flags
    void publish();                                                 // snapshot + lanes info
    void saveSession();
    juce::File sessionDir() const;
    static bool writeFlac(const juce::File& f, const wavestem::Channels& c);
    static bool readAudio(const juce::File& f, wavestem::Channels& c);
    static bool writeWav24(const juce::File& f, const wavestem::Channels& c);
    juce::String laneName(int i) const;
    wavestem::Channels mixDown();
    static juce::AudioProcessorValueTreeState::ParameterLayout layout();
    static BusesProperties buses();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(WaveStemProcessor)
};
