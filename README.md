# WGC Monitor ROI + YOLO26s V1.9

Windows 11 x64 application: Windows Graphics Capture + D3D11 ROI copy + ONNX Runtime DirectML inference.

## Model file

Put `cs1.6-26s-416-fp16.onnx` beside `WGCMonitorROI.exe` and the ONNX Runtime DLLs.

Expected model signature:
- Input: FP32 NCHW `[1,3,416,416]`
- Output: FP32 `[1,300,6]`
- YOLO26 end-to-end rows: `[x1,y1,x2,y2,score,class]`
- Default confidence threshold: 0.25

## V1.9 changes

- Splits the old combined consumer/inference loop into two independent threads.
- Scheduler samples the latest-frame mailbox at 180 Hz and never waits for ONNX Runtime.
- A dedicated single inference worker runs DirectML serially.
- A one-slot pending-frame mailbox overwrites stale pending frames instead of queuing them.
- Scheduler, inference, and readback threads use Windows ABOVE_NORMAL thread priority. The process is not set to High or Realtime priority.
- Adds inference completion latency, inference Run p95/max, and pending-frame overwrite metrics.
- Keeps V1.8 asynchronous D3D11 ROI readback and 120 Hz preview invalidation.

## Run

1. Extract the complete ZIP to one folder.
2. Keep `cs1.6-26s-416-fp16.onnx` beside the EXE and ONNX Runtime DLLs.
3. Double-click `WGCMonitorROI.exe`.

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
- `SchedulerTick/s` / `ConsumerTick/s`: independent scheduler cadence (target 180)
- `Inference/s`: completed DirectML inference calls
- `PendingOverwrite/s`: stale pending frames replaced by newer frames
- `InferInputAge`: capture age when inference begins
- `InferEndAge`: capture age when inference completes
- `MailboxAgeNow`: current newest mailbox frame age
- `ReadbackAge`: capture callback to CPU readback completion
- `Preprocess`, `Inference`, `InferenceP95/Max`, `Postprocess`: stage timing
- `InputMean`, `InputMax`, `OutputAbsMax`, `TopScore`, `RawRow0`: model diagnostics

The scheduler rate is intentionally independent from the actual inference throughput. If inference takes longer than the frame interval, intermediate frames are dropped and only the newest pending frame is retained. The scheduler can therefore remain near 180 Hz while Inference/s is lower.

The worker threads use ABOVE_NORMAL priority only; no High or Realtime process priority is applied. This does not guarantee the GPU driver will prioritize DirectML over a foreground game.

This is detection-only software. It does not move the mouse, fire, read game memory, or bypass anti-cheat.
