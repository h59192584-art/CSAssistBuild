@echo off
setlocal
cd /d "%~dp0"
set /p MODEL=Enter full path to the ONNX model: 
if not exist "%MODEL%" (echo Model not found.& pause & exit /b 1)
set /p SIDE=Input size [256/320/416]: 
if not "%SIDE%"=="256" if not "%SIDE%"=="320" if not "%SIDE%"=="416" (echo Invalid size.& pause & exit /b 1)
WGCMonitorROI.exe --capture monitor --model "%MODEL%" --model-size %SIDE% --roi %SIDE% --backend openvino --ov-input fp32 --ov-requests 1 --dispatch event --wgc-buffers 2 --no-preview --fixed-read-only --host-input
pause
