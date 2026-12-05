@echo off
setlocal
cd /d "%~dp0"
echo CSAssist V3.3.0-B580 - DXGI / three-slot direct RemoteTensor
echo Read-only start: two InferRequests, one in-flight credit, async callback, no preview.
WGCMonitorROI.exe --capture dxgi --backend openvino --ov-requests 2 --ov-inflight 1 --ov-async --ov-remote --remote-execution callback --gpu-sync auto --dispatch event --fixed-read-only --no-preview
pause
