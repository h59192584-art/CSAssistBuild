@echo off
setlocal
cd /d "%~dp0"
set /p MODEL=Enter the full path to your 256x256 ONNX model:
if not exist "%MODEL%" (
  echo Model file not found.
  pause
  exit /b 1
)
echo.
echo V1.44 READBACK A/B - fixed read-only, no mouse or device output
 echo 1. Legacy polling 1000 us (baseline)
 echo 2. Faster polling 500 us
 echo 3. Faster polling 250 us
 echo 4. Wake + query polling 250 us
 echo 5. OpenVINO per-operator profiling (diagnostic only; not a latency benchmark)
set /p MODE=Select 1-5:
set COMMON=--capture monitor --roi 256 --model "%MODEL%" --model-size 256 --backend openvino --ov-input fp32 --ov-queue-priority medium --ov-queue-throttle medium --dispatch event --wgc-buffers 2 --wgc-min-interval-ms 4 --no-preview --fixed-read-only
if "%MODE%"=="1" WGCMonitorROI.exe %COMMON% --readback-poll-us 1000
if "%MODE%"=="2" WGCMonitorROI.exe %COMMON% --readback-poll-us 500
if "%MODE%"=="3" WGCMonitorROI.exe %COMMON% --readback-poll-us 250
if "%MODE%"=="4" WGCMonitorROI.exe %COMMON% --readback-poll-us 250 --readback-wake
if "%MODE%"=="5" WGCMonitorROI.exe %COMMON% --ov-profile
if not "%MODE%"=="1" if not "%MODE%"=="2" if not "%MODE%"=="3" if not "%MODE%"=="4" if not "%MODE%"=="5" echo Invalid selection.
pause
