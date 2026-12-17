// WaveStem voice/artifact detection for the vocal stem.
// Works at 22.05 kHz on the mono vocal stem (and, when available, on the sum of the other stems).
const VA = (() => {
  const W = 1024, HOP = 256, NFFT = 2048, SR2 = 22050;

  function fftTables(n) {
    const rev = new Uint32Array(n), bits = Math.log2(n);
    for (let i = 0; i < n; i++) { let r = 0, x = i; for (let b = 0; b < bits; b++) { r = (r << 1) | (x & 1); x >>= 1; } rev[i] = r; }
    const cos = new Float64Array(n / 2), sin = new Float64Array(n / 2);
    for (let i = 0; i < n / 2; i++) { cos[i] = Math.cos(2 * Math.PI * i / n); sin[i] = -Math.sin(2 * Math.PI * i / n); }
    return { n, rev, cos, sin };
  }
  function fft(t, re, im) { // in place, forward
    const { n, rev, cos, sin } = t;
    for (let i = 0; i < n; i++) { const j = rev[i]; if (j > i) { let x = re[i]; re[i] = re[j]; re[j] = x; x = im[i]; im[i] = im[j]; im[j] = x; } }
    for (let size = 2; size <= n; size <<= 1) {
      const half = size >> 1, step = n / size;
      for (let s = 0; s < n; s += size) for (let k = 0; k < half; k++) {
        const c = cos[k * step], si = sin[k * step], a = s + k, b = a + half;
        const tr = re[b] * c - im[b] * si, ti = re[b] * si + im[b] * c;
        re[b] = re[a] - tr; im[b] = im[a] - ti; re[a] += tr; im[a] += ti;
      }
    }
  }
  function lowpass2x(x, sr) { // two cascaded biquads at 9 kHz, then keep every 2nd sample
    const f = 9000, w = 2 * Math.PI * f / sr, cs = Math.cos(w), al = Math.sin(w) / (2 * Math.SQRT1_2), a0 = 1 + al;
    const b0 = (1 - cs) / 2 / a0, b1 = (1 - cs) / a0, a1 = -2 * cs / a0, a2 = (1 - al) / a0;
    for (let pass = 0; pass < 2; pass++) { let x1 = 0, x2 = 0, y1 = 0, y2 = 0; for (let i = 0; i < x.length; i++) { const v = x[i], y = b0 * v + b1 * x1 + b0 * x2 - a1 * y1 - a2 * y2; x2 = x1; x1 = v; y2 = y1; y1 = y; x[i] = y; } }
    const o = new Float32Array(Math.floor(x.length / 2)); for (let i = 0; i < o.length; i++) o[i] = x[2 * i]; return o;
  }
  const mono = (chs) => { const n = chs[0].length, m = new Float32Array(n); for (const c of chs) for (let i = 0; i < n; i++) m[i] += c[i] / chs.length; return m; };

  // Per-frame features. vocal/acc: arrays of channels at 44.1 kHz (acc may be null).
  async function analyse(vocal, acc, onProgress) {
    const v = lowpass2x(mono(vocal), 44100), a = acc ? lowpass2x(mono(acc), 44100) : null;
    const nf = Math.max(1, Math.floor((v.length - W) / HOP) + 1);
    const T = fftTables(NFFT), win = new Float32Array(W);
    for (let i = 0; i < W; i++) win[i] = 0.5 - 0.5 * Math.cos(2 * Math.PI * i / (W - 1));
    // autocorrelation of the window, to undo its taper (Boersma)
    const wre = new Float64Array(NFFT), wim = new Float64Array(NFFT);
    for (let i = 0; i < W; i++) wre[i] = win[i];
    fft(T, wre, wim); for (let k = 0; k < NFFT; k++) { wre[k] = wre[k] * wre[k] + wim[k] * wim[k]; wim[k] = 0; }
    fft(T, wre, wim); const wacf = new Float64Array(NFFT); for (let k = 0; k < NFFT; k++) wacf[k] = wre[k] / wre[0];
    // 32 log-spaced bands, 90 Hz - 8 kHz
    const NB = 32, bandOf = new Int16Array(NFFT / 2).fill(-1);
    for (let k = 1; k < NFFT / 2; k++) { const f = k * SR2 / NFFT; if (f >= 90 && f < 8000) bandOf[k] = Math.min(NB - 1, Math.floor(Math.log(f / 90) / Math.log(8000 / 90) * NB)); }
    const tauMin = Math.floor(SR2 / 1100), tauMax = Math.ceil(SR2 / 70);
    const db = new Float32Array(nf), H = new Float32Array(nf), f0 = new Float32Array(nf), flat = new Float32Array(nf), corr = new Float32Array(nf), ratio = new Float32Array(nf);
    const re = new Float64Array(NFFT), im = new Float64Array(NFFT), are = new Float64Array(NFFT), aim = new Float64Array(NFFT);
    const vb = new Float64Array(NB), ab = new Float64Array(NB);
    for (let f = 0; f < nf; f++) {
      const o = f * HOP;
      re.fill(0); im.fill(0);
      for (let i = 0; i < W; i++) re[i] = v[o + i] * win[i];
      fft(T, re, im);
      vb.fill(0); let e = 0, lg = 0, cnt = 0;
      for (let k = 1; k < NFFT / 2; k++) {
        const p = re[k] * re[k] + im[k] * im[k], b = bandOf[k];
        if (b >= 0) { vb[b] += p; e += p; lg += Math.log(p + 1e-20); cnt++; }
        re[k] = p; im[k] = 0;
      }
      re[0] = re[0] * re[0] + im[0] * im[0]; im[0] = 0; re[NFFT / 2] = re[NFFT / 2] ** 2 + im[NFFT / 2] ** 2; im[NFFT / 2] = 0;
      for (let k = NFFT / 2 + 1; k < NFFT; k++) { re[k] = re[NFFT - k]; im[k] = 0; }
      db[f] = 10 * Math.log10(e / cnt + 1e-20);
      flat[f] = Math.exp(lg / cnt) / (e / cnt + 1e-20);
      // autocorrelation (power spectrum -> inverse FFT; real & symmetric so a forward FFT does it)
      fft(T, re, im);
      const r0 = re[0] || 1e-20; let best = 0, bt = 0;
      for (let t = tauMin + 1; t < tauMax; t++) {
        const n0 = re[t] / r0 / wacf[t];
        if (n0 > best && re[t] >= re[t - 1] && re[t] >= re[t + 1]) { best = n0; bt = t; }
      }
      H[f] = Math.min(1, best); f0[f] = bt ? SR2 / bt : 0;
      if (a) {
        are.fill(0); aim.fill(0);
        for (let i = 0; i < W; i++) are[i] = a[o + i] * win[i];
        fft(T, are, aim);
        ab.fill(0); let ea = 0;
        for (let k = 1; k < NFFT / 2; k++) { const b = bandOf[k]; if (b >= 0) { const p = are[k] * are[k] + aim[k] * aim[k]; ab[b] += p; ea += p; } }
        let dot = 0, nv = 0, na = 0;
        for (let b = 0; b < NB; b++) { const x = Math.sqrt(vb[b]), y = Math.sqrt(ab[b]); dot += x * y; nv += x * x; na += y * y; }
        corr[f] = nv && na ? dot / Math.sqrt(nv * na) : 0;
        ratio[f] = 10 * Math.log10((e + 1e-20) / (ea + 1e-20));
      }
      if (onProgress && f % 2000 === 0) { onProgress(f / nf); await new Promise(r => setTimeout(r, 0)); }
    }
    const act = Array.from(db).filter(x => x > -100).sort((p, q) => p - q);
    const ref = act.length ? act[Math.floor(act.length * 0.95)] : -20;
    return { nf, hopSec: HOP / SR2, db, H, f0, flat, corr, ratio, hasAcc: !!a, ref };
  }

  // Decide, per frame, what is voice. s: sensitivity 0..1 (higher removes more), protectMs.
  // Evidence, strongest first: level of the vocal stem against the other stems at the same moment
  // (leakage is far quieter than the instruments it leaks from), level against the sung parts,
  // pitched/harmonic content in the vocal range, spectral resemblance to the other stems.
  function decide(an, s, protectMs) {
    const { nf, db, H, f0, flat, corr, ratio, hasAcc, ref, hopSec } = an;
    const h0 = 0.30 + 0.25 * s;                 // harmonicity needed for a sung frame
    const lThr = ref - (44 - 16 * s);           // level needed, relative to the sung parts
    const rThr = -34 + 16 * s;                  // level needed against the instruments (dB)
    const core = new Uint8Array(nf), why = new Uint8Array(nf), strong = new Uint8Array(nf), weak = new Uint8Array(nf); // why: 0 quiet, 1 voice, 2 not voice-like, 3 leakage
    for (let f = 0; f < nf; f++) {
      const leak = hasAcc && (ratio[f] < rThr || (corr[f] > 0.85 && ratio[f] < rThr + 8));
      const voiced = H[f] > h0 && f0[f] >= 70 && f0[f] <= 1100 && flat[f] < 0.35;
      strong[f] = db[f] >= lThr && voiced && !leak ? 1 : 0;
      // a sung run, once started, carries on through its quieter, less stable frames (decays, glides)
      weak[f] = db[f] >= lThr - 8 && (!hasAcc || ratio[f] > rThr - 10) && H[f] > h0 - 0.15 ? 1 : 0;
      why[f] = db[f] < lThr ? 0 : leak ? 3 : voiced ? 1 : 2;
    }
    for (let f = 0; f < nf; f++) if (strong[f]) core[f] = 1;
    for (let f = 1; f < nf; f++) if (!core[f] && core[f - 1] && weak[f]) core[f] = 1;        // grow forward
    for (let f = nf - 2; f >= 0; f--) if (!core[f] && core[f + 1] && weak[f]) core[f] = 1;   // grow backward
    for (let f = 1; f < nf - 2; f++) if (!core[f] && core[f - 1] && (core[f + 1] || core[f + 2])) core[f] = 1;
    // a run needs at least 35 ms of confident singing, otherwise it is a blip
    const minStrong = Math.max(2, Math.round(0.035 / hopSec));
    for (let f = 0; f < nf;) { if (!core[f]) { f++; continue; } let e = f, k = 0; while (e < nf && core[e]) { k += strong[e]; e++; } if (k < minStrong) core.fill(0, f, e); f = e; }
    for (let f = 0; f < nf; f++) if (core[f]) why[f] = 1;
    // protect consonants before and breaths / decays after each sung run
    const pre = Math.round(protectMs * 0.5 / 1000 / hopSec), post = Math.round(protectMs / 1000 / hopSec);
    const keep = new Uint8Array(nf);
    for (let f = 0; f < nf; f++) if (core[f]) keep.fill(1, Math.max(0, f - pre), Math.min(nf, f + post + 1));
    // loud sounds that do not come from the instruments stay: breaths and sibilants belong to the performance
    const loud = ref - (26 - 12 * s);
    for (let f = 0; f < nf; f++) if (!keep[f] && db[f] >= loud && why[f] !== 3) keep[f] = 1;
    let removed = 0, leak = 0, other = 0;
    for (let f = 0; f < nf; f++) if (!keep[f]) { removed++; if (why[f] === 3) leak++; else if (why[f] === 2) other++; }
    return { keep, why, removed, leak, other };
  }
  return { analyse, decide, HOP_SEC: HOP / SR2 };
})();
