# CS 1.6 WGC + YOLO26s V1.13 — Intel Arc B580 A/B test

Windows 11 x64 executable: Windows Graphics Capture, D3D11 416×416 GPU ROI copy,
AVX2 preprocessing, OpenVINO GPU inference, and automatic performance logging.

## Why V1.13?

V1.12 user tests reported real inference throughput of about **35/s when the CS 1.6 window was focused**
and about **50/s when unfocused**. In the same run, the independent scheduler remained near 180 Hz.
OpenVINO GPU per-inference latency sometimes spiked beyond 50–100 ms despite low AVX2 preprocessing costs.
This indicates long-tail GPU execution/scheduling contention, not an issue resolved by a CPU thread
frequency number. **V1.13 is an experiment; dual-request mode is not guaranteed faster.**

## Main changes

- **OpenVINO 1-request baseline:** uses one compiled InferRequest and a LATENCY performance hint,
  matching the previous V1.12 single-request arrangement.
- **OpenVINO 2-request mode:** OpenVINO compiles with the THROUGHPUT performance hint and
  `ov::hint::num_requests(2)`; two independent, preallocated InferRequest objects are owned by
  separate inference workers. They may overlap GPU work instead of blocking each other on each inference.
- **Latest-frame mailbox:** capacity one, no growing queue. Intermediate frames are dropped when
  the workers cannot keep up.
- **Out-of-order result protection:** if a slower request finishes after a newer request, its
  detection boxes are not published over the newer detection result.
- **Per-second diagnostics:** `ActiveWorkers`, `SupersededResults/s`, true completed
  `Inference/s`, latency P50/P95/P99/Max, `PendingOverwrite/s`.
- **ForegroundExe** is now printed using the foreground window's process name, distinguishing
  a focused game from the preview or another application.
- Keeps V1.12 WGC, 4ms capture update hint, GPU readback worker, AVX2 preprocessing,
  optional no-preview mode, stale box suppression, and timestamped logs.

## Installation

1. Download the V1.13 ZIP and extract **all files** into one folder.
2. Copy your existing `cs1.6-26s-416-fp16.onnx` from V1.12 next to
   `WGCMonitorROI.exe`. The user model is not bundled.
3. Keep all DLLs/XML files beside the EXE.
4. Start either `Run_OpenVINO_1Request.bat` or `Run_OpenVINO_2Requests.bat`.
5. Run in the same game scene, focused, for a comparable 30–45 second interval.
6. Send the automatically saved `logs/perf_*.txt` files.
7. If two requests cause game stutter or worse P95 latency, close it and return to 1-request mode.

The executable still supports the original `Run_DirectML.bat` baseline.
OpenVINO will try to use the Intel GPU; if GPU initialization fails, the app falls back
to DirectML in single-thread mode and logs that fact.

## Startup scripts

- `Run_OpenVINO_1Request.bat` — default low-latency mode, one GPU request
- `Run_OpenVINO_2Requests.bat` — experimental two-request/throughput mode
- `Run_OpenVINO_2Requests_NoPreview.bat` — two-request mode without GPU/GDI preview window
- `Run_DirectML.bat` — previous single-request DirectML baseline

## Advanced command line

```text
WGCMonitorROI.exe --backend openvino --ov-requests 1
WGCMonitorROI.exe --backend openvino --ov-requests 2
WGCMonitorROI.exe --backend openvino --ov-requests 2 --no-preview
WGCMonitorROI.exe --backend directml --dml-queue normal
WGCMonitorROI.exe --preview-fps 30
WGCMonitorROI.exe --roi 416 --monitor 0
WGCMonitorROI.exe --model "C:\\path\\model.onnx"
```

## Reading the log

- `Inference/s`: completed inference runs, including results that arrived out of order
- `SupersededResults/s`: completed but discarded *older* detection results
- `ActiveWorkers`: one or two; DirectML always one
- `InferenceP50/P95/P99/Max`: recent per-request wall-clock inference time
- `InferEndAge`: age of the frame of the latest displayed detection when inference completed
- `WGCFrame/s` and `Readback/s`: fresh images delivered by the capture pipeline
- `ForegroundExe`: foreground process, for example `hl.exe`; do not assume OTHER means game
- `Focus`: whether the preview window has focus (PREVIEW/OTHER)
- `Provider`: which GPU backend actually started

Using two requests can increase throughput but may worsen game rendering or end-to-end latency.
The overall goal is stable low-latency detection under a *focused game*, not simply increasing
the number printed for the scheduler.

This is detection-only accessibility software. No mouse movement, automatic firing, reading game memory,
or anti-cheat bypass.
