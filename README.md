# CS 1.6 WGC + YOLO26s V1.14 — Monitor vs Game Window capture test

Windows 11 x64 prototype: Windows Graphics Capture (WGC), D3D11 GPU ROI copy,
AVX2 preprocessing, OpenVINO GPU inference, and timestamped performance logs.

## Purpose of V1.14

The user observed that inference throughput changes from about 50/s to about 35/s when the game window is focused, even though game FPS remains similar. Two possible causes are being tested separately:

1. GPU/driver feature contention (for example, a real active XeSS or other scaling feature).
2. Capturing the whole monitor with WGC rather than capturing the CS 1.6 window directly.

V1.14 adds a true WGC source selector:
- `--capture monitor`: the previous `CreateForMonitor` path.
- `--capture window --window-process hl.exe`: a new `CreateForWindow` path that captures the largest visible, non-minimized top-level window owned by the named process.
- Optional `--window-title <substring>` further filters candidate windows.
- `--list-windows` lists visible window process names, titles and client sizes to help identify the correct game process.
- The selected window's monitor is used to create the D3D11 device on the corresponding adapter.
- Both source modes use the same centered ROI size (416x416 by default), same model, same OpenVINO backend, and same preprocessing/readback path.
- Performance logs include `CaptureMode` and `CaptureTarget`, so monitor/window runs are distinguishable.
- Preserves V1.13 one-request and two-request OpenVINO modes, out-of-order result protection, and foreground process logging.

**Window mode expects a visible, non-minimized window.** Restore CS 1.6 before starting. The default game process name is `hl.exe`, commonly used by the Steam/GoldSrc CS 1.6 client. If it differs on this machine, use `Run_ListWindows.bat` and edit the BAT to pass the actual process name. A title substring can be added if multiple windows share the same process.

## Download and install

1. Download the V1.14 Windows x64 ZIP and extract all files to one folder.
2. Copy the existing `cs1.6-26s-416-fp16.onnx` model from V1.13 into the same folder as `WGCMonitorROI.exe`. The model is not included in the source build artifact.
3. Keep all DLL/XML runtime files together.
4. Start with the two **one-request** scripts below; they isolate capture mode without changing the inference concurrency.

## Recommended A/B sequence

Keep the CS 1.6 scene, resolution, ROI (416), game FPS cap, OpenVINO backend and one-request setting identical.

1. Run `Run_Monitor_1Request.bat`. Focus the game and test a consistent 30–45 seconds.
2. Close the app. Run `Run_Window_1Request.bat`. Focus the same game and repeat the same scene/time.
3. Compare the two `logs/perf_*.txt` files.
4. Only after the capture comparison, optionally compare `Run_Monitor_2Requests.bat` and `Run_Window_2Requests.bat`. Dual requests can improve throughput but can also compete with the game GPU workload.

For the separate XeSS/scaling hypothesis, first establish whether a scaling feature is actually active in the game/driver. If it is, disable only that feature and repeat the same one-request run. Do not change capture mode and scaling state at the same time; otherwise the result is ambiguous. CS 1.6 does not natively integrate XeSS, so do not assume a driver setting means XeSS is being used by this game.

## Startup scripts

- `Run_Monitor_1Request.bat` — whole monitor, one OpenVINO request (baseline)
- `Run_Window_1Request.bat` — CS 1.6 window, one request (capture-mode test)
- `Run_Monitor_2Requests.bat` — whole monitor, two requests (experimental)
- `Run_Window_2Requests.bat` — CS 1.6 window, two requests (experimental)
- `Run_ListWindows.bat` — list process names and window titles
- `Run_DirectML_Monitor.bat` — whole monitor, DirectML normal queue

## Advanced command line

```text
WGCMonitorROI.exe --capture monitor --backend openvino --ov-requests 1
WGCMonitorROI.exe --capture window --window-process hl.exe --backend openvino --ov-requests 1
WGCMonitorROI.exe --capture window --window-process hl.exe --window-title "Counter-Strike"
WGCMonitorROI.exe --capture monitor --backend openvino --ov-requests 2
WGCMonitorROI.exe --list-windows
WGCMonitorROI.exe --capture monitor --backend directml --dml-queue normal
```

## Log fields to compare

- `CaptureMode=MONITOR/WINDOW` and `CaptureTarget`: confirms the actual WGC source
- `ForegroundExe`: confirms the foreground app, for example `hl.exe`
- `WGCFrame/s`: new WGC frames delivered
- `Readback/s`: completed ROI readbacks
- `Inference/s`: completed inference requests
- `InferenceP50/P95/P99/Max`: inference wall-clock latency
- `InferInputAge` and `InferEndAge`: end-to-end image age
- `PendingOverwrite/s`: latest-frame mailbox overwrites
- `ActiveWorkers` and `SupersededResults/s`: one/two request behavior

Interpretation:
- If WINDOW increases WGCFrame/s or Readback/s and lowers age, monitor capture/compositor work may be part of the issue.
- If WINDOW capture is similar but inference remains slow, whole-monitor capture is unlikely to be the main inference bottleneck.
- If disabling an actually active scaling feature improves inference while capture mode stays fixed, GPU resource contention is supported.
- A higher inference count alone is not sufficient; compare P95/P99 and InferEndAge too.

This is detection-only accessibility research software. It does not move the mouse, fire, read game memory, or bypass anti-cheat.
