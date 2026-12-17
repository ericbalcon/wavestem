#include "Dsp.h"
#include "wsdf.h"

#include <algorithm>
#include <cmath>
#ifndef M_PI
 #define M_PI 3.14159265358979323846
#endif
#ifndef M_SQRT1_2
 #define M_SQRT1_2 0.70710678118654752440
#endif
#include <complex>

namespace wavestem {

// ---------------------------------------------------------------- resampler
static double besselI0(double x) {
    double s = 1, t = 1;
    for (int k = 1; k < 50; ++k) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; if (t < 1e-12 * s) break; }
    return s;
}

std::vector<float> resample(const std::vector<float>& x, double from, double to) {
    if (from == to || x.empty()) return x;
    const double ratio = to / from;
    const size_t n = x.size(), m = (size_t) std::llround((double) n * ratio);
    std::vector<float> y(m);
    const double cutoff = 0.97 * std::min(1.0, ratio);          // relative to the input Nyquist
    const int half = 32;                                         // zero crossings per side (at cutoff)
    const double beta = 8.6, i0b = besselI0(beta);
    const int taps = (int) std::ceil(half / cutoff);
    // table of the kernel, 512 phases
    const int PH = 512;
    std::vector<float> tab((size_t) (2 * taps + 1) * PH + 1);
    for (size_t i = 0; i < tab.size(); ++i) {
        double t = (double) i / PH - taps;                       // in input samples
        double s = t == 0 ? 1.0 : std::sin(M_PI * cutoff * t) / (M_PI * cutoff * t);
        double r = t / taps;
        double w = std::fabs(r) >= 1 ? 0 : besselI0(beta * std::sqrt(1 - r * r)) / i0b;
        tab[i] = (float) (cutoff * s * w);
    }
    for (size_t j = 0; j < m; ++j) {
        const double c = (double) j / ratio;                      // position in input
        const long i0 = (long) std::floor(c);
        const double frac = c - i0;
        double acc = 0;
        for (int k = -taps + 1; k <= taps; ++k) {
            const long idx = i0 + k;
            if (idx < 0 || idx >= (long) n) continue;
            const double t = (double) k - frac;                   // input offset from c
            const double p = (t + taps) * PH;
            const long pi = (long) p; const double pf = p - pi;
            if (pi < 0 || pi + 1 >= (long) tab.size()) continue;
            acc += x[(size_t) idx] * (tab[(size_t) pi] * (1 - pf) + tab[(size_t) pi + 1] * pf);
        }
        y[j] = (float) acc;
    }
    return y;
}

// ---------------------------------------------------------------- denoise
std::string denoise(const Channels& in, double sr, float atten, float beta, Channels& out,
                    const std::function<bool(float)>& progress) {
    const int LAG = 1440;                                        // DFN3 delay at 48 kHz
    out.clear();
    const size_t C = in.size();
    for (size_t c = 0; c < C; ++c) {
        std::vector<float> x48 = resample(in[c], sr, 48000.0);
        WsDf* st = wsdf_create(atten, beta);
        if (!st) return "Cannot start the denoise model";
        const size_t N = wsdf_frame_length(st);
        const size_t len = x48.size() + LAG;
        std::vector<float> pad(((len + N - 1) / N) * N, 0.f), y(pad.size(), 0.f);
        std::copy(x48.begin(), x48.end(), pad.begin());
        for (size_t i = 0; i < pad.size(); i += N) {
            wsdf_process(st, pad.data() + i, y.data() + i);
            if ((i / N) % 200 == 0 && progress && !progress(((float) c + (float) i / pad.size()) / (float) C)) { wsdf_free(st); return "cancelled"; }
        }
        wsdf_free(st);
        std::vector<float> a(y.begin() + LAG, y.begin() + LAG + (long) x48.size());
        for (auto& v : a) if (!std::isfinite(v)) v = 0.f;
        std::vector<float> back = resample(a, 48000.0, sr);
        back.resize(in[c].size(), 0.f);
        out.push_back(std::move(back));
    }
    if (progress) progress(1.f);
    return {};
}

// ---------------------------------------------------------------- vocal analysis (port of voice.js)
namespace {
struct FFTd {
    int n; std::vector<unsigned> rev; std::vector<double> cs, sn;
    explicit FFTd(int size) : n(size), rev((size_t) size), cs((size_t) size / 2), sn((size_t) size / 2) {
        int bits = 0; while ((1 << bits) < n) ++bits;
        for (int i = 0; i < n; ++i) { unsigned r = 0, x = (unsigned) i; for (int b = 0; b < bits; ++b) { r = (r << 1) | (x & 1); x >>= 1; } rev[i] = r; }
        for (int i = 0; i < n / 2; ++i) { cs[i] = std::cos(2 * M_PI * i / n); sn[i] = -std::sin(2 * M_PI * i / n); }
    }
    void run(double* re, double* im) const {
        for (int i = 0; i < n; ++i) { int j = (int) rev[i]; if (j > i) { std::swap(re[i], re[j]); std::swap(im[i], im[j]); } }
        for (int size = 2; size <= n; size <<= 1) {
            int half = size >> 1, step = n / size;
            for (int s = 0; s < n; s += size) for (int k = 0; k < half; ++k) {
                double c = cs[k * step], si = sn[k * step]; int a = s + k, b = a + half;
                double tr = re[b] * c - im[b] * si, ti = re[b] * si + im[b] * c;
                re[b] = re[a] - tr; im[b] = im[a] - ti; re[a] += tr; im[a] += ti;
            }
        }
    }
};

std::vector<float> monoOf(const Channels& chs) {
    std::vector<float> m(chs[0].size(), 0.f);
    for (auto& c : chs) for (size_t i = 0; i < m.size(); ++i) m[i] += c[i] / (float) chs.size();
    return m;
}
std::vector<float> lowpass2x(std::vector<float> x, double sr) {
    const double f = 9000, w = 2 * M_PI * f / sr, cs = std::cos(w), al = std::sin(w) / (2 * M_SQRT1_2), a0 = 1 + al;
    const double b0 = (1 - cs) / 2 / a0, b1 = (1 - cs) / a0, a1 = -2 * cs / a0, a2 = (1 - al) / a0;
    for (int pass = 0; pass < 2; ++pass) {
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        for (auto& v0 : x) { double v = v0, y = b0 * v + b1 * x1 + b0 * x2 - a1 * y1 - a2 * y2; x2 = x1; x1 = v; y2 = y1; y1 = y; v0 = (float) y; }
    }
    std::vector<float> o(x.size() / 2);
    for (size_t i = 0; i < o.size(); ++i) o[i] = x[2 * i];
    return o;
}
} // namespace

VoiceAnalysis analyseVoice(const Channels& vocal, const Channels& acc, const std::function<bool(float)>& progress) {
    const int W = 1024, HOP = 256, NFFT = 2048; const double SR2 = 22050;
    VoiceAnalysis an;
    std::vector<float> v = lowpass2x(monoOf(vocal), 44100), a;
    an.hasAcc = !acc.empty();
    if (an.hasAcc) a = lowpass2x(monoOf(acc), 44100);
    const int nf = std::max(1, (int) ((long) v.size() - W) / HOP + 1);
    an.nf = nf; an.hopSec = HOP / SR2;
    if ((int) v.size() < W) v.resize((size_t) W, 0.f);
    if (an.hasAcc && (int) a.size() < (int) v.size()) a.resize(v.size(), 0.f);
    FFTd T(NFFT);
    std::vector<double> win((size_t) W);
    for (int i = 0; i < W; ++i) win[i] = 0.5 - 0.5 * std::cos(2 * M_PI * i / (W - 1));
    std::vector<double> wre((size_t) NFFT, 0), wim((size_t) NFFT, 0);
    for (int i = 0; i < W; ++i) wre[i] = win[i];
    T.run(wre.data(), wim.data());
    for (int k = 0; k < NFFT; ++k) { wre[k] = wre[k] * wre[k] + wim[k] * wim[k]; wim[k] = 0; }
    T.run(wre.data(), wim.data());
    std::vector<double> wacf((size_t) NFFT);
    for (int k = 0; k < NFFT; ++k) wacf[k] = wre[k] / wre[0];
    const int NB = 32;
    std::vector<int> bandOf((size_t) NFFT / 2, -1);
    for (int k = 1; k < NFFT / 2; ++k) { double f = k * SR2 / NFFT; if (f >= 90 && f < 8000) bandOf[k] = std::min(NB - 1, (int) std::floor(std::log(f / 90) / std::log(8000.0 / 90) * NB)); }
    const int tauMin = (int) std::floor(SR2 / 1100), tauMax = (int) std::ceil(SR2 / 70);
    an.db.assign((size_t) nf, 0); an.H.assign((size_t) nf, 0); an.f0.assign((size_t) nf, 0); an.flat.assign((size_t) nf, 0);
    an.corr.assign((size_t) nf, 0); an.ratio.assign((size_t) nf, 0);
    std::vector<double> re((size_t) NFFT), im((size_t) NFFT), are((size_t) NFFT), aim((size_t) NFFT), vb((size_t) NB), ab((size_t) NB);
    for (int f = 0; f < nf; ++f) {
        const int o = f * HOP;
        std::fill(re.begin(), re.end(), 0.0); std::fill(im.begin(), im.end(), 0.0);
        for (int i = 0; i < W; ++i) re[i] = v[(size_t) o + i] * win[i];
        T.run(re.data(), im.data());
        std::fill(vb.begin(), vb.end(), 0.0);
        double e = 0, lg = 0; int cnt = 0;
        for (int k = 1; k < NFFT / 2; ++k) {
            double p = re[k] * re[k] + im[k] * im[k]; int b = bandOf[k];
            if (b >= 0) { vb[b] += p; e += p; lg += std::log(p + 1e-20); cnt++; }
            re[k] = p; im[k] = 0;
        }
        re[0] = re[0] * re[0] + im[0] * im[0]; im[0] = 0;
        re[NFFT / 2] = re[NFFT / 2] * re[NFFT / 2] + im[NFFT / 2] * im[NFFT / 2]; im[NFFT / 2] = 0;
        for (int k = NFFT / 2 + 1; k < NFFT; ++k) { re[k] = re[NFFT - k]; im[k] = 0; }
        an.db[f] = (float) (10 * std::log10(e / cnt + 1e-20));
        an.flat[f] = (float) (std::exp(lg / cnt) / (e / cnt + 1e-20));
        T.run(re.data(), im.data());
        const double r0 = re[0] != 0 ? re[0] : 1e-20; double best = 0; int bt = 0;
        for (int t = tauMin + 1; t < tauMax; ++t) {
            double n0 = re[t] / r0 / wacf[t];
            if (n0 > best && re[t] >= re[t - 1] && re[t] >= re[t + 1]) { best = n0; bt = t; }
        }
        an.H[f] = (float) std::min(1.0, best); an.f0[f] = bt ? (float) (SR2 / bt) : 0.f;
        if (an.hasAcc) {
            std::fill(are.begin(), are.end(), 0.0); std::fill(aim.begin(), aim.end(), 0.0);
            for (int i = 0; i < W; ++i) are[i] = a[(size_t) o + i] * win[i];
            T.run(are.data(), aim.data());
            std::fill(ab.begin(), ab.end(), 0.0); double ea = 0;
            for (int k = 1; k < NFFT / 2; ++k) { int b = bandOf[k]; if (b >= 0) { double p = are[k] * are[k] + aim[k] * aim[k]; ab[b] += p; ea += p; } }
            double dot = 0, nv = 0, na = 0;
            for (int b = 0; b < NB; ++b) { double xx = std::sqrt(vb[b]), yy = std::sqrt(ab[b]); dot += xx * yy; nv += xx * xx; na += yy * yy; }
            an.corr[f] = (nv > 0 && na > 0) ? (float) (dot / std::sqrt(nv * na)) : 0.f;
            an.ratio[f] = (float) (10 * std::log10((e + 1e-20) / (ea + 1e-20)));
        }
        if (progress && f % 2000 == 0 && !progress((float) f / nf)) break;
    }
    std::vector<float> act;
    for (float x : an.db) if (x > -100) act.push_back(x);
    std::sort(act.begin(), act.end());
    an.ref = act.empty() ? -20.f : act[(size_t) std::floor(act.size() * 0.95)];
    return an;
}

VoiceDecision decideVoice(const VoiceAnalysis& an, float s, float protectMs) {
    const int nf = an.nf;
    const float h0 = 0.30f + 0.25f * s, lThr = an.ref - (44 - 16 * s), rThr = -34 + 16 * s;
    std::vector<uint8_t> core((size_t) nf, 0), why((size_t) nf, 0), strong((size_t) nf, 0), weak((size_t) nf, 0);
    for (int f = 0; f < nf; ++f) {
        const bool leak = an.hasAcc && (an.ratio[f] < rThr || (an.corr[f] > 0.85f && an.ratio[f] < rThr + 8));
        const bool voiced = an.H[f] > h0 && an.f0[f] >= 70 && an.f0[f] <= 1100 && an.flat[f] < 0.35f;
        strong[f] = an.db[f] >= lThr && voiced && !leak;
        weak[f] = an.db[f] >= lThr - 8 && (!an.hasAcc || an.ratio[f] > rThr - 10) && an.H[f] > h0 - 0.15f;
        why[f] = an.db[f] < lThr ? 0 : leak ? 3 : voiced ? 1 : 2;
    }
    for (int f = 0; f < nf; ++f) if (strong[f]) core[f] = 1;
    for (int f = 1; f < nf; ++f) if (!core[f] && core[f - 1] && weak[f]) core[f] = 1;
    for (int f = nf - 2; f >= 0; --f) if (!core[f] && core[f + 1] && weak[f]) core[f] = 1;
    for (int f = 1; f < nf - 2; ++f) if (!core[f] && core[f - 1] && (core[f + 1] || core[f + 2])) core[f] = 1;
    const int minStrong = std::max(2, (int) std::lround(0.035 / an.hopSec));
    for (int f = 0; f < nf;) {
        if (!core[f]) { ++f; continue; }
        int e = f, k = 0; while (e < nf && core[e]) { k += strong[e]; ++e; }
        if (k < minStrong) std::fill(core.begin() + f, core.begin() + e, 0);
        f = e;
    }
    for (int f = 0; f < nf; ++f) if (core[f]) why[f] = 1;
    const int pre = (int) std::lround(protectMs * 0.5 / 1000 / an.hopSec), post = (int) std::lround(protectMs / 1000 / an.hopSec);
    VoiceDecision d; d.keep.assign((size_t) nf, 0);
    for (int f = 0; f < nf; ++f) if (core[f]) std::fill(d.keep.begin() + std::max(0, f - pre), d.keep.begin() + std::min(nf, f + post + 1), 1);
    const float loud = an.ref - (26 - 12 * s);
    for (int f = 0; f < nf; ++f) if (!d.keep[f] && an.db[f] >= loud && why[f] != 3) d.keep[f] = 1;
    for (int f = 0; f < nf; ++f) if (!d.keep[f]) { d.removed++; if (why[f] == 3) d.leak++; else if (why[f] == 2) d.other++; }
    d.why = std::move(why);
    return d;
}

void applyVoiceDecision(const VoiceAnalysis& an, const VoiceDecision& d, float depthDb, double sr,
                        Channels& v, Channels* oth) {
    const size_t n = v[0].size();
    const long hop = std::lround(an.hopSec * sr);
    const double floorG = depthDb >= 60 ? 0.0 : std::pow(10.0, -depthDb / 20.0);
    const double ka = 1 - std::exp(-1 / (0.003 * sr)), kr = 1 - std::exp(-1 / (0.06 * sr));
    double cur = d.keep[0] ? 1 : floorG;
    for (size_t i = 0; i < n; ++i) {
        const size_t fi = std::min((size_t) an.nf - 1, (size_t) (i / (size_t) hop));
        const double tg = d.keep[fi] ? 1 : floorG;
        cur += (tg - cur) * (tg > cur ? ka : kr);
        for (size_t c = 0; c < v.size(); ++c) {
            const float r = (float) (v[c][i] * (1 - cur));
            v[c][i] -= r;
            if (oth && c < oth->size()) (*oth)[c][i] += r;
        }
    }
}

} // namespace wavestem
