# Installing WaveStem

## macOS (10.15 Catalina or later, Intel or Apple Silicon)

1. Unzip `WaveStem-macOS.zip` and open `WaveStem-x.y.z-macOS.pkg`.
   - macOS 14 or earlier: if macOS refuses to open it, right-click the .pkg > Open > Open.
   - macOS 15 or later: System Settings > Privacy & Security > "Open Anyway".
2. The installer puts:
   - the Audio Unit in `/Library/Audio/Plug-Ins/Components/WaveStem.component`
   - the VST3 in `/Library/Audio/Plug-Ins/VST3/WaveStem.vst3`
   - the app in `/Applications/WaveStem.app`
   - the models (about 190 MB) in `/Library/Application Support/TripperMusic/WaveStem`
3. Logic: if WaveStem does not appear, Logic > Settings > Plug-in Manager > select WaveStem > Reset & Rescan Selection.

WaveStem is an instrument: insert it on a software instrument track. Its extra outputs
(Vocals, Drums, Bass, Other) appear when you choose the multi-output version in Logic.

## Windows 10 / 11 (64-bit)

1. Unzip `WaveStem-Windows.zip`.
2. Right-click `install-windows.bat` > Run as administrator. It copies:
   - `WaveStem.vst3` to `C:\Program Files\Common Files\VST3`
   - the models (`WaveStem Data`) to `C:\ProgramData\TripperMusic\WaveStem`
3. The standalone `WaveStem.exe` also works straight from the unzipped folder (it finds `WaveStem Data` next to it).

## Files WaveStem writes

`Documents/TripperMusic/WaveStem/`
- `Exports/`: default folder for exported WAV files
- `Sessions/`: the source and stems of each project (FLAC), so a project reopens without separating again.
  Delete old sessions here to free disk space.
- `ui-errors.txt`: interface errors, if any (send it to Eric with a screenshot).

## Using it

1. Drop a song on the Source panel (or click it to browse).
2. Choose the model (Music · 4 stems, or Voice · Denoise) and press Process. A 4-minute song
   takes a few minutes on the CPU; the screen shows the time left. Process becomes Cancel meanwhile.
3. Play, rebalance with Level / Pan / Mute / Solo, try Denoise and Clean artifacts on the vocals.
4. Export a lane, the mix, or everything; or drag a lane's waveform onto a DAW track.
