// WaveStem native stem separation: Hybrid Transformer Demucs v4 (htdemucs.onnx)
// run through ONNX Runtime 1.16.3, loaded at run time from a library path.
// Plain C++17, no JUCE dependency, so it can be tested on its own.
#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace wavestem {

// Loads the ONNX Runtime shared library once (dlopen / LoadLibrary) and initialises the C++ API.
// Returns an empty string on success, otherwise the error.
std::string loadOnnxRuntime(const std::string& libraryPath);
bool onnxRuntimeLoaded();

class Demucs {
public:
    static constexpr int kSampleRate = 44100;
    static constexpr int kSources = 4;               // drums, bass, other, vocals (model order)
    static const char* sourceName(int s);

    Demucs();
    ~Demucs();

    // Loads the model. threads <= 0 uses every core. Returns "" or the error.
    std::string load(const std::string& modelPath, int threads = 0);
    bool isLoaded() const;

    // Separates a 44.1 kHz stereo mix (C = 1 or 2 channels, N samples).
    // out[s][c] receives source s, channel c (always 2 channels), N samples.
    // progress(fraction) is called after every block; return false from it to cancel.
    // Returns "" on success, "cancelled", or the error.
    std::string separate(const float* const* chans, int C, int N, float overlap,
                         std::vector<std::vector<float>> (&out)[kSources],
                         const std::function<bool(float)>& progress);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace wavestem
