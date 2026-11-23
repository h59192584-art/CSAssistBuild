# WGC Monitor ROI + YOLO26s V1.12

Windows 11 x64 prototype for Intel Arc: Windows Graphics Capture, GPU ROI copy, YOLO26s detection, and automatic performance logging.

## What changed

Previous real-world tests showed that AVX2 preprocessing is about 0.2–0.4 ms, but DirectML inference sometimes jumps from 3–5 ms to 50–80+ ms when the CS 1.6 game is in the foreground. High-priority DirectML compute queues did not reliably fix the long-tail latency.

V1.12 adds:
- **Native OpenVINO GPU** as the default backend. OpenVINO chooses its own internal compute precision; the existing ONNX model's FP32 input is preserved exactly.
- **LATENCY performance hint** for a single low-latency inference request.
- **DirectML legacy A/B fallback** using the same capture, preprocessing, and model.
- **OpenVINO GPU model caching** under the model folder's `ov_cache` directory to reduce compilation work on later launches.
- **Preview exclusion** from WGC monitor capture via the standard Windows display-affinity API where supported, preventing screen-capture recursion.
- **Lower preview refresh** (60 Hz by default, configurable up to 240 Hz) without limiting GPU capture.
- **Headless benchmarking** (`--no-preview`) to measure inference without GDI drawing or preview focus.
- **Automatic performance logs**, stored as `logs/perf_YYYYMMDD_HHMMSS.txt`, so the user doesn't need to take screenshots.
- **Stale detection suppression**: old detection boxes disappear if their originating capture frame is older than 90 ms.
- Retains: latest-frame mailbox, independent 180 Hz scheduler, asynchronous D3D11 ROI readback, AVX2 BGRA-to-RGB preprocessing.

**Important:** Neither OpenVINO nor a 180 Hz scheduler guarantees 180 *distinct new* inferences per second. Real throughput is bounded by WGC new-frame delivery, GPU work, OS scheduling, and your model.

## Run (no Python, compilation, or drivers beyond the normal Intel GPU driver)

1. Download the Windows x64 GitHub Actions artifact and extract the entire ZIP into one folder.
2. Copy your existing `cs1.6-26s-416-fp16.onnx` model file from the previous version into the same folder as `WGCMonitorROI.exe`. The private model is intentionally not in the public source/release artifact.
3. Double-click `Run_OpenVINO_GPU.bat`.
4. For an identical DirectML comparison, close it and double-click `Run_DirectML.bat`.
5. For a performance test that removes preview drawing, double-click `Run_OpenVINO_NoPreview.bat`, return focus to the game, then close its console when finished.
6. Share the relevant text file from `logs` for analysis.

The OpenVINO GPU backend initializes only when OpenVINO's GPU plugin is available and the model compiles. Otherwise, a clearly logged error explains the failure, then the app attempts to fall back to standard DirectML.

Model input remains FP32 NCHW `[1,3,416,416]`; output remains `[1,300,6]`. The model's FP16 weights are not automatically the same thing as FP16 inputs. No unsafe reinterpreting of float data takes place.

## Controls

- `1`, `2`, `3`: 256, 320, 416 px ROI
- `+`, `-`: adjust ROI size
- `D`: capture-only diagnostic mode
- `S`: save ROI BMP to `captures`
- `Esc`: close preview
- In `--no-preview` mode, close its console window to exit.

## Optional arguments

```
WGCMonitorROI.exe --backend openvino
WGCMonitorROI.exe --backend directml --dml-queue normal
WGCMonitorROI.exe --backend openvino --no-preview
WGCMonitorROI.exe --preview-fps 30
WGCMonitorROI.exe --roi 416 --monitor 0
WGCMonitorROI.exe --model "C:\\path\\model.onnx"
```

## Console metrics

The program prints one `[PERF]` line per second and saves the same lines to a timestamped log:
- `WGCFrame/s`, `Readback/s`, `Inference/s`, `ConsumerTick/s`
- `PendingOverwrite/s` (dropped stale pending frames)
- `InferInputAge`, `InferEndAge`, `ReadbackAge`, `MailboxAgeNow`
- `PreprocessP50/P95/Max`, `InferenceP50/P95/P99/Max`
- `Focus=PREVIEW/OTHER` and `Provider=OpenVINO GPU/DirectML`

Run high-motion tests with the actual CS 1.6 game in the foreground. Static WGC source content may produce few new frames even with an 180 Hz screen.

This is detection-only accessibility research software. It does not move the mouse, shoot, read game memory, or bypass anti-cheat.
