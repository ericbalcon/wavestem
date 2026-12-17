// dsp_test denoise <in.wav> <out.wav>
// dsp_test clean <vocals.wav> <drums.wav> <bass.wav> <other.wav> <outdir> [sens protect depth]
#include "../src/engine/Dsp.h"
#include "wavio.h"
#include <chrono>
using namespace wavestem;
int main(int argc, char** argv) {
    std::string m = argv[1]; int sr = 0;
    auto t0 = std::chrono::steady_clock::now();
    if (m == "denoise") {
        Channels in, out; readWav(argv[2], in, sr);
        auto e = denoise(in, sr, 100.f, 0.f, out, nullptr);
        if (!e.empty()) { printf("%s\n", e.c_str()); return 1; }
        writeWav(argv[3], out[0], out[out.size() > 1 ? 1 : 0], sr);
    } else {
        Channels v, d, b, o; readWav(argv[2], v, sr); readWav(argv[3], d, sr); readWav(argv[4], b, sr); readWav(argv[5], o, sr);
        for (Channels* c : {&v, &d, &b, &o}) if (c->size() == 1) c->push_back((*c)[0]);
        Channels acc = d; for (int c = 0; c < 2; ++c) for (size_t i = 0; i < acc[c].size() && i < b[c].size(); ++i) acc[c][i] += b[c][i] + o[c][i];
        auto an = analyseVoice(v, acc, nullptr);
        float s = argc > 7 ? atof(argv[7]) : 0.5f, p = argc > 8 ? atof(argv[8]) : 200, dp = argc > 9 ? atof(argv[9]) : 60;
        auto dd = decideVoice(an, s, p);
        applyVoiceDecision(an, dd, dp, sr, v, &o);
        printf("nf %d removed %.0f%% leak %.0f%% other %.0f%%\n", an.nf, 100.0 * dd.removed / an.nf, 100.0 * dd.leak / an.nf, 100.0 * dd.other / an.nf);
        writeWav(std::string(argv[6]) + "/vocals.wav", v[0], v[1], sr); writeWav(std::string(argv[6]) + "/other.wav", o[0], o[1], sr);
    }
    printf("%.2fs\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
}
