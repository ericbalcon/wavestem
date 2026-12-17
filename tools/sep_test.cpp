// Command line test of the native engines (no JUCE):
//   sep_test <onnxruntime lib> <htdemucs.onnx> <in.wav 44.1k> <outdir> [overlap]
#include "../src/engine/Demucs.h"
#include "wavio.h"
#include <chrono>

int main(int argc, char** argv) {
    if (argc < 5) { fprintf(stderr, "usage\n"); return 1; }
    std::string e = wavestem::loadOnnxRuntime(argv[1]);
    if (!e.empty()) { fprintf(stderr, "%s\n", e.c_str()); return 1; }
    wavestem::Demucs d;
    auto t0 = std::chrono::steady_clock::now();
    e = d.load(argv[2]);
    if (!e.empty()) { fprintf(stderr, "%s\n", e.c_str()); return 1; }
    auto t1 = std::chrono::steady_clock::now();
    std::vector<std::vector<float>> in; int sr = 0;
    if (!readWav(argv[3], in, sr)) { fprintf(stderr, "bad wav\n"); return 1; }
    const float* ch[2] = {in[0].data(), in[in.size() > 1 ? 1 : 0].data()};
    std::vector<std::vector<float>> out[4];
    for (auto& o : out) o.resize(2);
    e = d.separate(ch, (int) in.size(), (int) in[0].size(), argc > 5 ? (float) atof(argv[5]) : 0.25f, out,
                   [](float f) { fprintf(stderr, "\r%3d%%", (int) (f * 100)); return true; });
    auto t2 = std::chrono::steady_clock::now();
    if (!e.empty()) { fprintf(stderr, "%s\n", e.c_str()); return 1; }
    for (int s = 0; s < 4; ++s) writeWav(std::string(argv[4]) + "/" + wavestem::Demucs::sourceName(s) + ".wav", out[s][0], out[s][1], sr);
    printf("\nload %.1fs  separate %.1fs for %.1fs of audio\n",
           std::chrono::duration<double>(t1 - t0).count(), std::chrono::duration<double>(t2 - t1).count(), in[0].size() / (double) sr);
    return 0;
}
