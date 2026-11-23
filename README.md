# WGC Monitor ROI + YOLO26s V1.11

Windows x64 application: Windows Graphics Capture + D3D11 ROI copy + ONNX Runtime DirectML inference.

## Model file

The build artifact does not contain the user's private ONNX model. Copy the existing
`cs1.6-26s-416-fp16.onnx` from the V1.10 folder into the same directory as
`WGCMonitorROI.exe` and the runtime DLLs.

Expected model signature:
- Input: FP32 NCHW `[1,3,416,416]`
- Output: FP32 `[1,300,6]`
- YOLO26 end-to-end rows: `[x1,y1,x2,y2,score,class]`
- Default confidence threshold: 0.25

## V1.11 changes

- Retains V1.10 AVX2 preprocessing, cached resize maps, and reusable FP32 input tensor.
- Adds an experimental ONNX Runtime DirectML DML1 path using an application-created D3D12 compute queue.
- Default launch requests a HIGH-priority compute queue. If the driver rejects HIGH, it falls back to NORMAL priority and reports this in the provider name.
- If DML1 device/provider initialization fails, the app falls back to the original DirectML provider.
- Includes `Run_HighPriorityQueue.bat` and `Run_NormalQueue.bat` for A/B testing.
- No parallel Run calls are added: DirectML session execution remains serialized.
- No changes to WGC capture, ROI size, detection threshold, or model output parsing.

## Run

1. Extract the complete ZIP to one folder.
2. Copy `cs1.6-26s-416-fp16.onnx` from your V1.10 folder beside `WGCMonitorROI.exe`.
3. Keep all runtime DLLs in the same folder.
4. For the first test, run `Run_HighPriorityQueue.bat`.
5. For the comparison test, run `Run_NormalQueue.bat`.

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
- `--dml-queue high|normal`: choose the experimental DML1 queue mode or the original DirectML provider

## Console metrics

- `WGCFrame/s`: WGC frames delivered
- `Readback/s`: newest completed ROI frames published
- `SchedulerTick/s`: independent scheduler cadence (target 180)
- `Inference/s`: completed DirectML inference calls
- `PendingOverwrite/s`: stale pending frames replaced by newer frames
- `InferInputAge`: capture age when inference begins
- `InferEndAge`: capture age when inference completes
- `PreprocessBackend`: AVX2 gather or scalar fallback
- `PreprocessP50/P95/Max`: input conversion latency percentiles
- `InferenceP50/P95/P99/Max`: DirectML Run latency percentiles

## Important

The HIGH queue is an experiment, not a guaranteed speedup. It may change how the GPU schedules this app relative to the game. If game rendering becomes less smooth, close the app and use `Run_NormalQueue.bat`. Compare both modes under the same scene and focus state.

This is detection-only software. It does not move the mouse, fire, read game memory, or bypass anti-cheat.
