@echo off
setlocal
cd /d "%~dp0"
echo CSAssist V3.1.9 - GPU Remote diagnostic (fixed read-only; no device output)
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
echo Sample interval: every 120 dispatched inference frames. Each sample compares direct OpenCL D3D11-acquire readback against the old RemoteTensor::copy_to path and D3D11 NCHW buffer. The runtime also validates the imported D3D11 resource identity and performs explicit acquire/release synchronization before inference.
echo.
WGCMonitorROI.exe --capture monitor --roi %ROI% --backend openvino --ov-requests 1 --dispatch event --wgc-buffers 2 --wgc-min-interval-ms 4 --ov-remote --remote-execution callback --gpu-sync fence --gpu-diag --gpu-diag-every 120 --fixed-read-only --no-preview %MODELARG%
pause
