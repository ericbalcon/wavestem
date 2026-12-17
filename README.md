# WaveStem

AI stem separation and voice cleanup, by Eric Tripper. Personal use.

- **Music · 4 stems**: splits a song into Vocals, Drums, Bass and Other (Hybrid Transformer Demucs v4).
- **Voice · Denoise**: splits a voice recording into Voice and Noise (DeepFilterNet3).
- **Denoise** on the vocal stem, and **Clean artifacts**: removes what is not singing between vocal
  phrases (instrument leakage, noises) and moves it to Other. Sensitivity, Protect and Depth knobs.
- Level, Pan, Mute, Solo per lane, Master, red analog VU meters.
- Export each lane or everything as 24-bit WAV. In a DAW, drag a lane's waveform onto a track.

## Formats

| | Engine | Where |
|---|---|---|
| Web page (`web/dist/WaveStem.html`) | ONNX Runtime Web (WebGPU or WASM) in the browser | any modern browser |
| Plugin: AU, VST3, Standalone | native C++ (ONNX Runtime 1.16.3, DeepFilterNet in Rust) | macOS 10.15+ (Intel and Apple Silicon), Windows 10+ |

The plugin is an instrument with 5 stereo outputs: Mix, plus Vocals, Drums, Bass and Other for
routing each stem to its own DAW channel. Playback follows the host transport (the stems start at
the beginning of the project); with the host stopped, the plugin's own Play button plays them.

## Layout

```
src/engine/   Demucs.cpp (separation), Dsp.cpp (resampler, denoise, Clean artifacts)  - no JUCE
src/plugin/   JUCE processor and WebView editor
native/wsdf/  Rust wrapper around DeepFilterNet3 (model built in)
web/          the page: app.html (UI, also the plugin UI), worker.js, voice.js, vendor/, build.py
ui/index.html built page embedded in the plugin (python3 web/build.py)
tests/        PipelineTest (load, separate, play, export, restore), test audio generator
tools/        command line tests of the engines
```

## Building

```
python3 web/build.py                                  # page -> web/dist and ui/index.html
(cd native/wsdf && cargo build --release)             # DeepFilterNet wrapper
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --target WaveStem_Standalone
```
The models are not in the repository: CI fetches `htdemucs.onnx` (npm package `demucs@1.0.0`) and
ONNX Runtime 1.16.3, and the installer puts them in `/Library/Application Support/TripperMusic/WaveStem`
(Windows: `C:\ProgramData\TripperMusic\WaveStem`).

## Licences

- Demucs weights (Meta): personal and research use only.
- DeepFilterNet (MIT/Apache-2.0), ONNX Runtime (MIT), the `demucs` JS package (MIT).
- JUCE 8: AGPLv3 unless you hold a JUCE licence.
