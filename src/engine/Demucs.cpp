// HTDemucs inference. The signal processing around the network (spectrogram in, complex mask
// and inverse spectrogram out, block overlap-add) follows the reference demucs code.
//
// Note: the JavaScript port this started from cropped the inverse STFT 4096 samples short,
// which left NaN in the last ~2476 samples of every 7.8 s block. Here the inverse STFT keeps
// the requested length, as torch.istft does.
#define ORT_API_MANUAL_INIT
#include "onnxruntime_cxx_api.h"
#include "Demucs.h"

#include <algorithm>
#include <cmath>
#ifndef M_PI
 #define M_PI 3.14159265358979323846
#endif
#ifndef M_SQRT1_2
 #define M_SQRT1_2 0.70710678118654752440
#endif
#include <complex>
#include <mutex>
#include <thread>

#if defined(_WIN32)
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#else
 #include <dlfcn.h>
#endif

namespace wavestem {

// ---------------------------------------------------------------- runtime loading
static std::mutex gOrtMutex;
static bool gOrtReady = false;

std::string loadOnnxRuntime(const std::string& path) {
    std::lock_guard<std::mutex> lk(gOrtMutex);
    if (gOrtReady) return {};
    typedef const OrtApiBase*(ORT_API_CALL * GetBaseFn)(void);
    GetBaseFn getBase = nullptr;
#if defined(_WIN32)
    int wn = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    std::wstring w((size_t) std::max(0, wn), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &w[0], wn);
    HMODULE h = LoadLibraryExW(w.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!h) return "Cannot load " + path;
    getBase = (GetBaseFn) GetProcAddress(h, "OrtGetApiBase");
#else
    void* h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) { const char* e = dlerror(); return std::string("Cannot load ONNX Runtime: ") + (e ? e : path); }
    getBase = (GetBaseFn) dlsym(h, "OrtGetApiBase");
#endif
    if (!getBase) return "OrtGetApiBase not found in " + path;
    const OrtApi* api = getBase()->GetApi(ORT_API_VERSION);
    if (!api) return "This ONNX Runtime does not offer API version " + std::to_string(ORT_API_VERSION);
    Ort::InitApi(api);
    gOrtReady = true;
    return {};
}
bool onnxRuntimeLoaded() { std::lock_guard<std::mutex> lk(gOrtMutex); return gOrtReady; }

// ---------------------------------------------------------------- FFT (radix 2, size 4096)
namespace {
using cpx = std::complex<float>;

struct FFT {
    int n = 0, logn = 0;
    std::vector<int> rev;
    std::vector<cpx> tw;       // e^{-2 pi i k / n}
    std::vector<float> win;    // periodic Hann
    explicit FFT(int size) : n(size) {
        while ((1 << logn) < n) ++logn;
        rev.resize(n);
        for (int i = 0; i < n; ++i) { int r = 0; for (int b = 0; b < logn; ++b) if (i & (1 << b)) r |= 1 << (logn - 1 - b); rev[i] = r; }
        tw.resize(n / 2);
        for (int k = 0; k < n / 2; ++k) { double a = -2.0 * M_PI * k / n; tw[k] = cpx((float) std::cos(a), (float) std::sin(a)); }
        win.resize(n);
        for (int i = 0; i < n; ++i) win[i] = (float) (0.5 * (1.0 - std::cos(2.0 * M_PI * i / n)));
    }
    void run(cpx* a, bool inverse) const {
        for (int i = 0; i < n; ++i) if (i < rev[i]) std::swap(a[i], a[rev[i]]);
        for (int len = 2; len <= n; len <<= 1) {
            const int half = len >> 1, step = n / len;
            for (int i = 0; i < n; i += len)
                for (int j = 0; j < half; ++j) {
                    cpx w = tw[j * step]; if (inverse) w = std::conj(w);
                    cpx u = a[i + j], v = a[i + j + half] * w;
                    a[i + j] = u + v; a[i + j + half] = u - v;
                }
        }
    }
};

constexpr int NFFT = 4096, HOP = 1024, NFREQ = 2048;          // model uses bins 0..2047
constexpr int SEG = 343980;                                    // floor(7.8 * 44100)

inline int reflectIndex(int i, int L) {                        // torch reflect padding
    if (L == 1) return 0;
    while (i < 0 || i >= L) { if (i < 0) i = -i; if (i >= L) i = 2 * (L - 1) - i; }
    return i;
}

// spec(): x of length SEG (one channel) -> z[freq][frame] for frames 0..le-1
// le = ceil(SEG / HOP); pad = 1536 reflect on the left, pad + le*HOP - SEG on the right,
// then a centred STFT (reflect pad of NFFT/2) and frames 2..2+le kept, last bin dropped.
void spec(const FFT& fft, const float* x, int L, std::vector<cpx>& z, int& le) {
    le = (L + HOP - 1) / HOP;
    const int pad = HOP / 2 * 3;
    const int padR = pad + le * HOP - L;
    const int P = L + pad + padR;                              // padded length
    // centred stft on the padded signal: frames f start at f*HOP - NFFT/2 (reflect)
    z.assign((size_t) NFREQ * le, cpx());
    std::vector<cpx> buf(NFFT);
    const float norm = 1.0f / std::sqrt((float) NFFT);
    auto padded = [&](int i) -> float {                        // first padding (reflect around x)
        return x[reflectIndex(i - pad, L)];
    };
    for (int t = 0; t < le; ++t) {
        const int frame = t + 2;
        const int start = frame * HOP - NFFT / 2;
        for (int i = 0; i < NFFT; ++i) {
            int idx = reflectIndex(start + i, P);              // second (centre) padding
            buf[i] = cpx(padded(idx) * fft.win[i] * norm, 0.f);
        }
        fft.run(buf.data(), false);
        for (int f = 0; f < NFREQ; ++f) z[(size_t) f * le + t] = buf[f];
    }
}

// ispec(): z[freq][frame] (NFREQ x T) -> time signal of length L.
// The frequency axis is padded with one zero bin, the time axis with 2 zero frames on each side,
// then a centred inverse STFT of length le = HOP*ceil(L/HOP) + 2*pad, cropped [pad, pad+L).
void ispec(const FFT& fft, const cpx* z, int T, int L, float* out, std::vector<cpx>& buf,
           std::vector<float>& acc, std::vector<float>& wsum) {
    const int pad = HOP / 2 * 3;
    const int le = HOP * ((L + HOP - 1) / HOP) + 2 * pad;
    const int frames = T + 4;
    acc.assign((size_t) le, 0.f); wsum.assign((size_t) le, 0.f);
    buf.resize(NFFT);
    const float norm = std::sqrt((float) NFFT);
    for (int fr = 0; fr < frames; ++fr) {
        const int t = fr - 2;
        if (t < 0 || t >= T) {
            // zero frame: contributes only to the window sum
        } else {
            buf[0] = z[(size_t) 0 * T + t];
            for (int f = 1; f < NFREQ; ++f) { buf[f] = z[(size_t) f * T + t]; buf[NFFT - f] = std::conj(buf[f]); }
            buf[NFREQ] = cpx(0.f, 0.f);                        // padded Nyquist bin
            buf[0] = cpx(buf[0].real(), 0.f);
            fft.run(buf.data(), true);
        }
        const int start = fr * HOP - NFFT / 2;
        for (int i = 0; i < NFFT; ++i) {
            const int o = start + i;
            if (o < 0 || o >= le) continue;
            const float w = fft.win[i];
            if (t >= 0 && t < T) acc[o] += buf[i].real() / NFFT * w * norm;
            wsum[o] += w * w;
        }
    }
    for (int i = 0; i < L; ++i) { const int o = pad + i; out[i] = wsum[o] > 1e-8f ? acc[o] / wsum[o] : 0.f; }
}
} // namespace

// ---------------------------------------------------------------- model
struct Demucs::Impl {
    std::unique_ptr<Ort::Env> env;
    std::unique_ptr<Ort::Session> session;
    std::string in0, in1, out0, out1;
    FFT fft{NFFT};
};

const char* Demucs::sourceName(int s) {
    static const char* n[] = {"drums", "bass", "other", "vocals"};
    return (s >= 0 && s < kSources) ? n[s] : "";
}

Demucs::Demucs() : impl(new Impl) {}
Demucs::~Demucs() = default;
bool Demucs::isLoaded() const { return impl->session != nullptr; }

std::string Demucs::load(const std::string& modelPath, int threads) {
    if (!onnxRuntimeLoaded()) return "ONNX Runtime is not loaded";
    try {
        if (!impl->env) impl->env.reset(new Ort::Env(ORT_LOGGING_LEVEL_WARNING, "WaveStem"));
        Ort::SessionOptions so;
        if (threads <= 0) threads = (int) std::max(1u, std::thread::hardware_concurrency());
        so.SetIntraOpNumThreads(threads);
        so.SetInterOpNumThreads(1);
        so.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
#if defined(_WIN32)
        int wn = MultiByteToWideChar(CP_UTF8, 0, modelPath.c_str(), -1, nullptr, 0);
        std::wstring w((size_t) std::max(0, wn), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, modelPath.c_str(), -1, &w[0], wn);
        impl->session.reset(new Ort::Session(*impl->env, w.c_str(), so));
#else
        impl->session.reset(new Ort::Session(*impl->env, modelPath.c_str(), so));
#endif
        Ort::AllocatorWithDefaultOptions al;
        impl->in0 = impl->session->GetInputNameAllocated(0, al).get();
        impl->in1 = impl->session->GetInputNameAllocated(1, al).get();
        impl->out0 = impl->session->GetOutputNameAllocated(0, al).get();
        impl->out1 = impl->session->GetOutputNameAllocated(1, al).get();
    } catch (const std::exception& e) {
        impl->session.reset();
        return std::string("Cannot load the stem model: ") + e.what();
    }
    return {};
}

std::string Demucs::separate(const float* const* chans, int C, int N, float overlap,
                             std::vector<std::vector<float>> (&out)[kSources],
                             const std::function<bool(float)>& progress) {
    if (!impl->session) return "The stem model is not loaded";
    if (N <= 0 || C <= 0) return "Empty audio";
    overlap = std::min(0.9f, std::max(0.0f, overlap));

    // normalise by the mono mix (as the reference implementation does)
    double mean = 0, var = 0;
    for (int i = 0; i < N; ++i) { double s = 0; for (int c = 0; c < C; ++c) s += chans[c][i]; mean += s / C; }
    mean /= N;
    for (int i = 0; i < N; ++i) { double s = 0; for (int c = 0; c < C; ++c) s += chans[c][i]; double d = s / C - mean; var += d * d; }
    double sd = std::sqrt(var / N); if (!(sd > 1e-8)) sd = 1.0;
    std::vector<float> mix[2];
    for (int c = 0; c < 2; ++c) {
        mix[c].resize((size_t) N);
        const float* src = chans[std::min(c, C - 1)];
        for (int i = 0; i < N; ++i) mix[c][i] = (float) ((src[i] - mean) / sd);
    }

    for (int s = 0; s < kSources; ++s) { out[s][0].assign((size_t) N, 0.f); out[s][1].assign((size_t) N, 0.f); }
    std::vector<float> wsum((size_t) N, 0.f);

    // triangular overlap-add weight
    std::vector<float> weight(SEG);
    const int half = SEG / 2;
    for (int i = 0; i < SEG; ++i) weight[i] = (float) (i <= half ? i + 1 : SEG - i);
    const float wmax = *std::max_element(weight.begin(), weight.end());
    for (auto& w : weight) w /= wmax;

    const int stride = std::max(1, (int) std::floor((1.0f - overlap) * SEG));
    const int total = (N + stride - 1) / stride;
    Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    std::vector<float> chunk((size_t) 2 * SEG), mag;
    std::vector<cpx> z[2], ibuf;
    std::vector<float> acc, ws, tmp((size_t) SEG);
    const char* inNames[] = {impl->in0.c_str(), impl->in1.c_str()};
    const char* outNames[] = {impl->out0.c_str(), impl->out1.c_str()};

    int k = 0;
    for (int off = 0; off < N; off += stride, ++k) {
        // TensorChunk(mix, off, SEG).padded(SEG): the chunk is centred in the SEG window
        const int len = std::min(SEG, N - off);
        const int delta = SEG - len;
        const int start = off - delta / 2;
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < SEG; ++i) {
                const int j = start + i;
                chunk[(size_t) c * SEG + i] = (j >= 0 && j < N) ? mix[c][j] : 0.f;
            }
        int le = 0;
        for (int c = 0; c < 2; ++c) spec(impl->fft, chunk.data() + (size_t) c * SEG, SEG, z[c], le);
        // magnitude(): [1, 4, NFREQ, le] = re0, im0, re1, im1
        mag.resize((size_t) 4 * NFREQ * le);
        for (int c = 0; c < 2; ++c)
            for (size_t i = 0; i < (size_t) NFREQ * le; ++i) {
                mag[(size_t) (2 * c) * NFREQ * le + i] = z[c][i].real();
                mag[(size_t) (2 * c + 1) * NFREQ * le + i] = z[c][i].imag();
            }
        const int64_t shMix[] = {1, 2, SEG};
        const int64_t shMag[] = {1, 4, NFREQ, le};
        Ort::Value ins[2] = {
            Ort::Value::CreateTensor<float>(mem, chunk.data(), chunk.size(), shMix, 3),
            Ort::Value::CreateTensor<float>(mem, mag.data(), mag.size(), shMag, 4)};
        std::vector<Ort::Value> res;
        try {
            res = impl->session->Run(Ort::RunOptions{nullptr}, inNames, ins, 2, outNames, 2);
        } catch (const std::exception& e) {
            return std::string("Stem model error: ") + e.what();
        }
        const float* x = res[0].GetTensorData<float>();   // [1, S, 4, NFREQ, T]
        const float* xt = res[1].GetTensorData<float>();  // [1, S, 2, SEG]
        auto shp = res[0].GetTensorTypeAndShapeInfo().GetShape();
        const int T = (int) shp.back();
        std::vector<cpx> zz((size_t) NFREQ * T);
        // centre trim back to the chunk length, then weighted add
        const int trim = delta / 2;
        for (int s = 0; s < kSources; ++s)
            for (int c = 0; c < 2; ++c) {
                const float* re = x + (((size_t) s * 4 + 2 * c) * NFREQ) * T;
                const float* im = x + (((size_t) s * 4 + 2 * c + 1) * NFREQ) * T;
                for (size_t i = 0; i < (size_t) NFREQ * T; ++i) zz[i] = cpx(re[i], im[i]);
                ispec(impl->fft, zz.data(), T, SEG, tmp.data(), ibuf, acc, ws);
                const float* tb = xt + ((size_t) s * 2 + c) * SEG;
                float* o = out[s][c].data() + off;
                for (int t = 0; t < len; ++t) {
                    const float v = tmp[trim + t] + tb[trim + t];
                    if (std::isfinite(v)) o[t] += weight[t] * v;
                }
            }
        for (int t = 0; t < len; ++t) wsum[(size_t) off + t] += weight[t];
        if (progress && !progress((float) (k + 1) / (float) total)) return "cancelled";
    }
    for (int s = 0; s < kSources; ++s)
        for (int c = 0; c < 2; ++c) {
            float* o = out[s][c].data();
            for (int i = 0; i < N; ++i) o[i] = (wsum[i] > 0 ? o[i] / wsum[i] : 0.f) * (float) sd + (float) mean;
        }
    return {};
}

} // namespace wavestem
