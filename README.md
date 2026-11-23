# WGC Monitor ROI + YOLO26s V1.10

Windows x64 application: Windows Graphics Capture + D3D11 ROI copy + ONNX Runtime DirectML inference.

## Model file

The build artifact does not contain the user's private ONNX model. Copy the existing
`cs1.6-26s-416-fp16.onnx` from the V1.9 folder into the same directory as
`WGCMonitorROI.exe` and the ONNX Runtime DLLs.

Expected model signature:
- Input: FP32 NCHW `[1,3,416,416]`
- Output: FP32 `[1,300,6]`
- YOLO26 end-to-end rows: `[x1,y1,x2,y2,score,class]`
- Default confidence threshold: 0.25

## V1.10 changes

- AVX2 BGRA-to-RGB/NCHW preprocessing, runtime-dispatched only when Windows reports AVX2 support.
- Scalar fallback remains available for CPUs without AVX2.
- AVX2 implementation uses eight-pixel gathers and writes directly into planar FP32 model input.
- Precomputed resize coordinate maps are reused until ROI dimensions change.
- FP32 input tensor storage is allocated once and reused for every inference.
- Five DirectML warm-up runs are completed before live capture starts, reducing first-use compilation/allocation effects.
- Adds preprocessing backend name and per-stage P50/P95/P99/max measurements for the most recent one-second window.
- Keeps the V1.9 independent 180 Hz scheduler and one-slot latest-frame inference mailbox.
- Keeps single-session serialized DirectML inference; no parallel ORT sessions are created.

## Run

1. Extract the complete ZIP to one folder.
2. Copy `cs1.6-26s-416-fp16.onnx` from your V1.9 folder beside `WGCMonitorROI.exe`.
3. Keep all ONNX Runtime DLLs in the same folder.
4. Double-click `WGCMonitorROI.exe`.

Defaults to primary monitor, centered 416x416 ROI.

Hotkeys:
- `1`: 256x256 ROI
- `2`: 320x320 ROI
- `3`: 416x416 ROI
- `+` / `-`: change ROI size
- `D`: toggle diagnostic mode
- `S`: save current ROI bitmap
- `Esc`: quit

Optional arguments:
- `--model <path>`
- `--monitor <index>`
- `--roi <pixels>`
- `--offset-x <pixels>`, `--offset-y <pixels>`
- `--cpu`: CPU diagnostic fallback

## Console metrics

- `WGCFrame/s`: WGC frames delivered
- `Readback/s`: newest completed ROI frames published
- `SchedulerTick/s`: independent scheduler cadence (target 180)
- `Inference/s`: completed DirectML inference calls
- `PendingOverwrite/s`: stale pending frames replaced by newer frames
- `InferInputAge`: capture age when inference begins
- `InferEndAge`: capture age when inference completes
- `ReadbackAge`: capture callback to CPU readback completion
- `PreprocessBackend`: AVX2 gather or scalar fallback
- `PreprocessP50/P95/Max`: input conversion latency percentiles
- `InferenceP50/P95/P99/Max`: DirectML Run latency percentiles
- `PostprocessP95/Max`: output parsing latency
- `InputMean`, `InputMax`, `OutputAbsMax`, `TopScore`, `RawRow0`: model diagnostics

The scheduler rate is intentionally independent from actual inference throughput. If DirectML
takes longer than the frame interval, intermediate frames are dropped and only the newest
pending frame is retained.

The AVX2 path is isolated in its own translation unit and selected only when Windows reports
AVX2 support. It is not enabled globally, so unsupported CPUs use the scalar fallback safely.

This is detection-only software. It does not move the mouse, fire, read game memory, or bypass anti-cheat.
