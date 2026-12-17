# WaveStem — rules for working on this repository

WaveStem is Eric Tripper's stem separator / voice cleaner (personal use). One HTML page
(`web/app.html`) is both the stand-alone browser version and the plugin UI. In the plugin, all audio
work is native: separation, denoise, Clean artifacts, playback and export. Web Audio is never used
in the plugin (it would bypass the DAW track), and the page's model worker is not started there.

## Architecture
- `src/engine/Demucs.cpp`: HTDemucs through ONNX Runtime **1.16.3** loaded at run time
  (dlopen / LoadLibrary, `ORT_API_MANUAL_INIT`). 1.16.3 is the newest release whose x86_64 macOS build
  runs on Catalina (minos 10.14); 1.17+ need macOS 11, 1.21+ need 13.3. Do not upgrade.
  The spectrogram code follows torch: the inverse STFT keeps the requested length (the JS original
  cropped 4096 samples and produced NaN at every block end; fixed in `web/vendor/dsp.js` too).
- `src/engine/Dsp.cpp`: sinc resampler, DeepFilterNet denoise (48 kHz, 1440-sample delay),
  Clean artifacts (line-by-line port of `web/voice.js`; keep both identical).
- `native/wsdf`: Rust static library around libDF (DeepFilterNet pinned to commit 7b14b89, lockfile from
  that repo: tract 0.21 / ndarray 0.15). Windows builds it with `+crt-static` (JUCE uses /MT).
  `native/wsdf/vendor/tract-linalg` (0.21.4) is patched to never use Apple AMX: AMX kernels crash with
  SIGILL in VMs (CI) and on Apple M4+. Keep that patch if tract is ever updated.
- `src/plugin/PluginProcessor.cpp`: worker thread for jobs (Load, LoadBytes, Process, Vocal, Restore,
  Resnap); the audio thread reads an immutable snapshot (resampled to the host rate) through a
  try-lock only. Outputs: Mix + 4 aux stereo buses (not in Standalone). Host transport wins while
  the host plays; otherwise the UI transport. APVTS params: lvl/pan/mute/solo 0..3, master.
- Sessions: `Documents/TripperMusic/WaveStem/Sessions/<id>/` holds source + stems (FLAC 24-bit);
  the plugin state stores the id and settings, so a project plays again without the editor.
- Models: `/Library/Application Support/TripperMusic/WaveStem` (mac), `%ProgramData%\TripperMusic\WaveStem`
  or `WaveStem Data` next to the binary (Windows), `Documents/TripperMusic/WaveStem/Models` (fallback).
- Bridge (`src/plugin/PluginEditor.cpp`): UI -> native: hello, uiError, openFile, fileBegin/fileChunk/fileEnd
  (dropped files, base64 chunks), process, cancel, mode, vocal, transport, param, export, dragLane, uiScale,
  settings, reveal. Native -> UI: restore, params, lanes (2048 waveform columns per lane + overlay), st (30 Hz
  status: text, progress, position, VU, model LEDs), exported.
  The UI emits no param until `restore` arrived, and only params the user changed.
- `WAVESTEM_AUTOLOAD=<file>` makes the standalone load and separate a file at start-up (CI screenshot).

## macOS / AU checklist (Eric's Mac: Intel, macOS Catalina 10.15.7)
- `CMAKE_OSX_DEPLOYMENT_TARGET=10.13`, universal `arm64;x86_64`; CI checks `lipo` and the x86_64 minos.
  Rust is built for both targets with `MACOSX_DEPLOYMENT_TARGET=10.13` and joined with lipo.
- The page runs in old Safari WebKit: no `color-mix()`, `:has()`, CSS nesting, `@container`, `.at()`,
  `structuredClone`, `?.`/`??` (the worker text is exempt: it never runs in the plugin). Flex `gap` has a
  `.nogap` fallback. The page script is `(function(){ ... })();`, never a bare block. `web/build.py`
  makes the output pure ASCII and asserts the banned features.
- Vendor "Eric Tripper"; AU `aumu`, PLUGIN_CODE `Wstm`, MANUFACTURER `Trpm` — never change after release.
- Editor 16:9: 1600x900 (scales 100/85/70 %).
- Installer: `.pkg` with a required Models component. postinstall kills AudioComponentRegistrar and removes
  old copies of WaveStem only. **Never delete the Audio Unit caches** anywhere. Bump `VERSION` in
  CMakeLists.txt at every release instead.
- CI must pass: universal + min OS, codesign, pkg install, PipelineTest native **and** x86_64 under
  Rosetta, auval native + Rosetta, pluginval strictness 5 (VST3 + AU, Windows VST3), standalone smoke test.

## Tests
- `tools/sep_test`, `tools/dsp_test`: engines from the command line (SDR against known stems).
- `PipelineTest` (`-DWAVESTEM_PIPELINE_TEST=ON`): load, separate, play at 48 kHz, mute/solo, Clean
  artifacts, export, state restore, denoise mode. `tests/make_test_audio.py` writes its inputs.
- Before changing the UI: test the page in a browser and with a mocked `window.__JUCE__`.

## Releases
Bump VERSION, push, then on GitHub: Releases > Draft a new release > tag `vX.Y.Z` > Publish.
The workflow attaches WaveStem-macOS.zip (pkg) and WaveStem-Windows.zip.

## Licensing
Demucs weights: personal and research use only — WaveStem must not be sold with them.
JUCE 8 closed-source use needs a JUCE licence, otherwise AGPLv3. This repository is public.
