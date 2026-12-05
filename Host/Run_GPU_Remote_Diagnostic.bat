@echo off
setlocal
cd /d "%~dp0"
echo CSAssist V3.3.0-B580 - Direct RemoteTensor diagnostic (fixed read-only; no device output)
echo.
set /p MODEL=Enter ONNX model full path (leave blank to use the default model beside this EXE):
set /p ROI=Capture ROI size (default 640):
if not defined ROI set ROI=640
set MODELARG=
if not "%MODEL%"=="" (
  if not exist "%MODEL%" (
    echo Model file not found: "%MODEL%"
    pause
    exit /b 1
  )
  set MODELARG=--model "%MODEL%"
)
echo.
echo Keep the game visible on the selected primary monitor and use a changing scene.
echo Sample interval: every 120 dispatched inference frames. Each sample reads the actual D3D11 RemoteTensor input through the diagnostic-only OpenCL readback queue. Normal inference does not perform this readback. For normal operation start CSAssist.exe instead.
echo.
WGCMonitorROI.exe --capture dxgi --roi %ROI% --backend openvino --ov-requests 2 --ov-inflight 1 --ov-async --dispatch event --ov-remote --remote-execution callback --gpu-sync auto --gpu-diag --gpu-diag-every 120 --fixed-read-only --no-preview %MODELARG%
pause
