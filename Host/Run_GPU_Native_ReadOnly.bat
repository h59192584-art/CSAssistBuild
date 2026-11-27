@echo off
setlocal
cd /d "%~dp0"
set "SIDE=256"
set /p SIDE=Model input size (256 / 320 / 416, default 256):
if "%SIDE%"=="256" goto model
if "%SIDE%"=="320" goto model
if "%SIDE%"=="416" goto model
echo Invalid model size.
pause
exit /b 1
:model
set /p MODEL=Full ONNX or IR XML file path:
if not exist "%MODEL%" (
  echo Model file not found.
  pause
  exit /b 1
)
echo V1.45 native GPU input preview. Output disabled; startup parity checks and fallback.
WGCMonitorROI.exe --capture monitor --roi %SIDE% --model "%MODEL%" --model-size %SIDE% --backend openvino --ov-requests 1 --ov-input fp32 --ov-remote --dispatch event --wgc-buffers 2 --wgc-min-interval-ms 4 --no-preview --fixed-read-only
pause
