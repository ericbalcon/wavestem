// WaveStem processing worker: HTDemucs (ONNX Runtime Web) + DeepFilterNet3 (wasm)
/*DSP*/
/*APPLY*/
/*DFGLUE*/

let session = null, cpuSession = null, modelBytes = null, backend = 'none', inNames, outNames;
let dfReady = false;
let faultTest = null; // test hook: simulate the GPU tail glitch ('tail') or an uncovered glitch ('mid')

function makeModel(getSession, inject) {
  return {
    sources: ['drums', 'bass', 'other', 'vocals'],
    samplerate: 44100,
    segment: 7.8,
    validLength(length) {
      const t = Math.floor(this.segment * this.samplerate);
      if (t < length) throw new Error('chunk longer than training length');
      return t;
    },
    async forward(mix, magspec) {
      const sess = await getSession();
      const feeds = {};
      feeds[inNames[0]] = new ort.Tensor('float32', mix.data, mix.shape);
      feeds[inNames[1]] = new ort.Tensor('float32', magspec.data, magspec.shape);
      const r = await sess.run(feeds);
      const a = r[outNames[0]], b = r[outNames[1]];
      const outXt = { data: b.data, shape: b.dims };
      if (inject && faultTest) {
        const d = outXt.data, n = d.length, T = outXt.shape[outXt.shape.length - 1];
        if (faultTest === 'tail') d.fill(NaN, n - 2476, n);            // same pattern as seen on WebGPU
        if (faultTest === 'mid') d.fill(NaN, n - T + 100000, n - T + 102476); // a hole no neighbour covers
      }
      return { outX: { data: a.data, shape: a.dims }, outXt };
    }
  };
}
const model = makeModel(async () => session, true);
const cpuModel = makeModel(async () => {
  if (!cpuSession) cpuSession = backend === 'CPU' ? session : await ort.InferenceSession.create(new Uint8Array(modelBytes), { executionProviders: ['wasm'] });
  return cpuSession;
}, false);

async function initDemucs(ortUrl, wasmBase, bytes) {
  if (!self.ort) importScripts(ortUrl);
  ort.env.wasm.wasmPaths = wasmBase;
  ort.env.wasm.numThreads = self.crossOriginIsolated ? Math.min(8, navigator.hardwareConcurrency || 4) : 1;
  modelBytes = bytes;
  const tries = [];
  if (navigator.gpu) tries.push(['webgpu']);
  tries.push(['wasm']);
  let lastErr;
  for (const eps of tries) {
    try {
      session = await ort.InferenceSession.create(new Uint8Array(bytes), { executionProviders: eps });
      backend = eps[0] === 'webgpu' ? 'GPU' : 'CPU';
      inNames = session.inputNames; outNames = session.outputNames;
      return backend;
    } catch (e) { lastErr = e; }
  }
  throw lastErr;
}

// Overlap-add over blocks that ignores invalid (NaN/Inf) samples. WebGPU sometimes returns
// garbage at the end of a block; the neighbouring block covers that zone, so it is rebuilt from it.
// Any zone no block covers validly is recomputed on the CPU.
async function splitsSafe(mix, progress, overlap) {
  const [, C, N] = mix.shape, S = model.sources.length;
  const out = new Float32Array(S * C * N), wsum = new Float32Array(S * C * N);
  const seg = Math.floor(model.samplerate * model.segment), stride = Math.floor((1 - overlap) * seg);
  const w = new Float32Array(seg), half = Math.floor(seg / 2);
  for (let i = 0; i < seg; i++) w[i] = i <= half ? i + 1 : seg - i;
  const wmax = Math.max(...w.subarray(half - 1, half + 2)); for (let i = 0; i < seg; i++) w[i] /= wmax;
  const total = Math.ceil(N / stride), bad = [];
  let invalid = 0;
  // The model's last few thousand output samples of each block are unreliable (wrong values or NaN,
  // vocals right channel above all). Every block but the last is followed by one that covers that zone,
  // so it is left out and rebuilt from the next block.
  const TAIL = 4096;
  const accumulate = (res, off, onlyEmpty, last) => {
    const L = res.shape[res.shape.length - 1]; let nb = 0;
    const cut = last || onlyEmpty ? L : Math.max(0, L - TAIL);
    for (let s = 0; s < S; s++) for (let c = 0; c < C; c++) {
      const ob = (s * C + c) * N + off, rb = (s * C + c) * L;
      for (let t = 0; t < L; t++) {
        if (t >= cut) continue;
        if (onlyEmpty && wsum[ob + t] > 0) continue;
        const v = res.data[rb + t];
        if (Number.isFinite(v)) { out[ob + t] += w[t] * v; wsum[ob + t] += w[t]; } else nb++;
      }
    }
    return nb;
  };
  progress(0, total, 0);
  let k = 0;
  for (let off = 0; off < N; off += stride) {
    const res = await applyInference(model, new TensorChunk(mix, off, seg));
    const nb = accumulate(res, off, false, off + stride >= N);
    if (nb) { invalid += nb; bad.push(off); }
    progress(++k, total, invalid);
  }
  let recomputed = 0;
  for (const off of bad) {
    const L = Math.min(seg, N - off); let hole = false;
    for (let s = 0; s < S && !hole; s++) for (let c = 0; c < C && !hole; c++) {
      const ob = (s * C + c) * N + off; for (let t = 0; t < L; t++) if (wsum[ob + t] === 0) { hole = true; break; }
    }
    if (!hole) continue;
    const res = await applyInference(cpuModel, new TensorChunk(mix, off, seg));
    accumulate(res, off, true, true); recomputed++;
  }
  for (let i = 0; i < out.length; i++) out[i] = wsum[i] > 0 ? out[i] / wsum[i] : 0;
  return { data: out, invalid, recomputed };
}

async function initDF(bytes) {
  await __wbg_init({ module_or_path: new Uint8Array(bytes) });
  dfReady = true;
}

async function runDemucs(channels, overlap, id) {
  const C = channels.length, N = channels[0].length;
  const data = new Float32Array(C * N);
  let mean = 0;
  for (let i = 0; i < N; i++) { let s = 0; for (let c = 0; c < C; c++) s += channels[c][i]; mean += s / C; }
  mean /= N;
  let v = 0;
  for (let i = 0; i < N; i++) { let s = 0; for (let c = 0; c < C; c++) s += channels[c][i]; const d = s / C - mean; v += d * d; }
  const std = Math.sqrt(v / N) || 1;
  for (let c = 0; c < C; c++) for (let i = 0; i < N; i++) data[c * N + i] = (channels[c][i] - mean) / std;
  const t0 = performance.now();
  const res = await splitsSafe({ data, shape: [1, C, N] }, (step, total, invalid) => {
    postMessage({ id, type: 'progress', step, total, invalid, elapsed: performance.now() - t0 });
  }, overlap);
  const out = {}, transfer = [];
  model.sources.forEach((name, s) => {
    const chs = [];
    for (let c = 0; c < C; c++) {
      const a = new Float32Array(N), off = s * C * N + c * N;
      for (let i = 0; i < N; i++) a[i] = res.data[off + i] * std + mean;
      chs.push(a); transfer.push(a.buffer);
    }
    out[name] = chs;
  });
  return { out, transfer, invalid: res.invalid, recomputed: res.recomputed };
}

const DF_LAG = 1440; // DeepFilterNet3 algorithmic delay at 48 kHz (3 hops of 480)
function runDF(channels, atten, beta, id) {
  const out = [], transfer = [];
  const total = channels.length;
  channels.forEach((x, ci) => {
    const st = df_create_default(atten);
    if (beta > 0) df_set_post_filter_beta(st, beta);
    const N = df_get_frame_length(st);
    const len = x.length + DF_LAG;
    const padded = new Float32Array(Math.ceil(len / N) * N); padded.set(x);
    const y = new Float32Array(padded.length);
    for (let i = 0; i < padded.length; i += N) {
      y.set(df_process_frame(st, padded.subarray(i, i + N)), i);
      if ((i / N) % 400 === 0) postMessage({ id, type: 'progress', step: ci + i / padded.length, total });
    }
    df_free(st);
    const a = y.slice(DF_LAG, DF_LAG + x.length);
    for (let i = 0; i < a.length; i++) if (!Number.isFinite(a[i])) a[i] = 0;
    out.push(a); transfer.push(a.buffer);
  });
  return { out, transfer };
}

onmessage = async (e) => {
  const m = e.data, id = m.id;
  try {
    if (m.type === 'initDemucs') {
      const b = await initDemucs(m.ortUrl, m.wasmBase, m.bytes);
      postMessage({ id, type: 'done', backend: b });
    } else if (m.type === 'initDF') {
      await initDF(m.bytes);
      postMessage({ id, type: 'done' });
    } else if (m.type === 'demucs') {
      faultTest = m.faultTest || null;
      const { out, transfer, invalid, recomputed } = await runDemucs(m.channels, m.overlap, id);
      postMessage({ id, type: 'done', stems: out, invalid, recomputed }, transfer);
    } else if (m.type === 'denoise') {
      const { out, transfer } = runDF(m.channels, m.atten, m.beta, id);
      postMessage({ id, type: 'done', channels: out }, transfer);
    }
  } catch (err) {
    postMessage({ id, type: 'error', message: String(err && err.message || err) });
  }
};
