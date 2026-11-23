# WGC Monitor ROI + YOLO26s V1.8

Windows 11 x64 application: Windows Graphics Capture + D3D11 ROI copy + ONNX Runtime DirectML inference.

## Model file

Put `cs1.6-26s-416-fp16.onnx` beside `WGCMonitorROI.exe` and the ONNX Runtime DLLs.

Expected model signature:
- Input: FP32 NCHW `[1,3,416,416]`
- Output: FP32 `[1,300,6]`
- YOLO26 end-to-end output rows: `[x1,y1,x2,y2,score,class]`
- Default confidence threshold: 0.25

The app selects the DXGI adapter driving the chosen monitor and initializes ONNX Runtime DirectML on that adapter. `--cpu` is only a diagnostic fallback.

## V1.8 changes

- WGC callback now only submits a GPU ROI copy; it no longer maps staging textures or copies pixels back to CPU.
- A separate readback worker polls D3D11 event queries every 1 ms and maps only the newest completed ROI.
- Explicit asynchronous `ID3D11DeviceContext::Flush()` submits copy/query work so DONOTFLUSH polling does not wait for an incidental driver flush.
- D3D11 immediate-context and staging-slot access is serialized between capture and readback threads.
- Preview invalidation is capped at 120 Hz.
- Preview takes a short snapshot under the mailbox lock and performs GDI drawing after releasing the lock.
- Console output distinguishes WGC frame arrival, completed readbacks, and inference throughput.
- Added input brightness and raw output diagnostics to investigate empty detections.

## Run

1. Extract the complete ZIP to one folder.
2. Keep the ONNX model beside the EXE and runtime DLLs.
3. Double-click `WGCMonitorROI.exe`.

Defaults to the primary monitor and centered 416x416 ROI.

Hotkeys:
- `1`: 256x256 ROI
- `2`: 320x320 ROI
- `3`: 416x416 ROI
- `+` / `-`: change ROI size
- `D`: toggle diagnostic mode (inference and ROI submission pause)
- `S`: save current ROI bitmap to `captures`
- `Esc`: quit

Optional command line:
- `--model <path>`
- `--monitor <index>`
- `--roi <pixels>`
- `--offset-x <pixels>`, `--offset-y <pixels>`
- `--cpu`

## Console metrics

- `WGCFrame/s`: WGC frame callbacks that delivered a frame
- `Readback/s`: newest completed ROI frames published to the CPU mailbox
- `Inference/s`: completed inference runs on fresh ROI frames
- `ConsumerTick/s`: latest-frame consumer loop cadence
- `InferInputAge`: age of the selected capture frame when inference began
- `MailboxAgeNow`: current age of the newest published ROI
- `ReadbackAge`: capture callback to completed CPU readback duration
- `Preprocess`, `Inference`, `Postprocess`: stage durations
- `InputMean`, `InputMax`: normalized pixel brightness diagnostics
- `OutputAbsMax`, `TopScore`, `RawRow0`: raw ONNX output diagnostics
- `ReadbackSkipped`: capture frames skipped because all staging slots were occupied

Compositor/event gaps can grow when the source display is static; they are not equivalent to GPU inference time or readback latency. Compare WGCFrame/s, Readback/s, InferInputAge, and ReadbackAge when diagnosing pipeline delay.

This version is detection-only. It draws class IDs and confidence scores. It does not move the mouse, fire, read game memory, or bypass anti-cheat.
