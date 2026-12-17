// WaveStem offline DSP helpers: sinc resampler, DeepFilterNet denoise, vocal artifact cleaning.
// Plain C++17 (no JUCE) so the engines can be tested from the command line.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace wavestem {

using Channels = std::vector<std::vector<float>>;

// Windowed-sinc (Kaiser) resampler, offline, any rational-ish ratio. Output length round(n*to/from).
std::vector<float> resample(const std::vector<float>& x, double from, double to);

// DeepFilterNet3 on each channel at 48 kHz (resampled from/to sr). atten: max reduction in dB
// (100 = full). beta: post filter (0 = off). progress(fraction) returns false to cancel.
std::string denoise(const Channels& in, double sr, float atten, float beta, Channels& out,
                    const std::function<bool(float)>& progress);

// ---- Clean artifacts: per-frame analysis of the vocal stem, then a keep/remove decision.
struct VoiceAnalysis {
    int nf = 0;
    double hopSec = 256.0 / 22050.0;
    std::vector<float> db, H, f0, flat, corr, ratio;
    bool hasAcc = false;
    float ref = -20.f;
};
struct VoiceDecision {
    std::vector<uint8_t> keep, why;   // why: 0 quiet, 1 voice, 2 not voice-like, 3 leakage
    int removed = 0, leak = 0, other = 0;
};

// vocal: the vocal stem (44.1 kHz). acc: sum of the other stems (may be empty).
VoiceAnalysis analyseVoice(const Channels& vocal, const Channels& acc, const std::function<bool(float)>& progress);
VoiceDecision decideVoice(const VoiceAnalysis& an, float sensitivity, float protectMs);
// Applies the decision: removed sound is taken out of vocal and added to other (if not empty).
// depthDb >= 60 removes fully.
void applyVoiceDecision(const VoiceAnalysis& an, const VoiceDecision& d, float depthDb, double sr,
                        Channels& vocal, Channels* other);

} // namespace wavestem
