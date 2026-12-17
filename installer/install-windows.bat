@echo off
rem WaveStem for Windows: copies the VST3 and the model files. Run as administrator.
set HERE=%~dp0
xcopy /E /I /Y "%HERE%WaveStem.vst3" "%CommonProgramFiles%\VST3\WaveStem.vst3" >nul
mkdir "%ProgramData%\TripperMusic\WaveStem" 2>nul
copy /Y "%HERE%WaveStem Data\htdemucs.onnx" "%ProgramData%\TripperMusic\WaveStem\" >nul
copy /Y "%HERE%WaveStem Data\onnxruntime.dll" "%ProgramData%\TripperMusic\WaveStem\" >nul
echo WaveStem installed. Rescan plug-ins in your DAW.
pause
