@echo off
setlocal
cd /d "%~dp0"
set "OV_VERBOSE=1"
set "OV_GPU_HOST_TIME_PROFILING=2"
set "OV_GPU_LIST_LAYERS=1"
echo CSAssist V3.3.0-B580 - RemoteTensor parity diagnostics
echo Read-only DXGI capture; two remote runs and two HOST reference runs per startup pattern.
echo OpenVINO verbose logging and host-side GPU profiling are enabled for this process.
WGCMonitorROI.exe --capture dxgi --backend openvino --ov-requests 2 --ov-inflight 1 --ov-async --ov-remote --remote-execution callback --gpu-sync auto --dispatch event --fixed-read-only --no-preview
pause
