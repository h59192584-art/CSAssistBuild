# WGC Monitor ROI + YOLO26s V1.7

Windows 11 x64 application: Windows Graphics Capture + D3D11 ROI copy + ONNX Runtime DirectML inference.

## Model file

The model is intentionally not stored in this repository. Put the user's model file in the same folder as `WGCMonitorROI.exe` and the ONNX Runtime DLLs, with this exact filename:

`cs1.6-26s-416-fp16.onnx`

The app validates the model input/output at startup:
- Input: FP32 NCHW `[1,3,416,416]`
- Output: FP32 `[1,300,6]`
- YOLO26 end-to-end output rows: `[x1,y1,x2,y2,score,class]`
- Default confidence threshold: 0.25

The program automatically selects the DXGI adapter driving the selected monitor and passes that adapter index to ONNX Runtime DirectML. Use `--cpu` only as a diagnostic fallback.

## Run

1. Extract the complete GitHub Actions artifact into one folder.
2. Copy `cs1.6-26s-416-fp16.onnx` into that same folder.
3. Double-click `WGCMonitorROI.exe`.

The app defaults to the primary monitor and a centered 416x416 ROI.

Hotkeys:
- `1`: 256x256 ROI
- `2`: 320x320 ROI
- `3`: 416x416 ROI
- `+` / `-`: change ROI size
- `D`: toggle capture diagnostic mode (turns inference off while enabled)
- `S`: save current ROI bitmap
- `Esc`: quit

Optional command line:
- `--model <path>`: use another ONNX model path
- `--monitor <index>`: select monitor index
- `--roi <pixels>`: initial ROI size
- `--offset-x <pixels>`, `--offset-y <pixels>`: shift ROI center
- `--cpu`: CPU-only diagnostic mode (not recommended for performance testing)

## Console metrics

One line per second:
- `NewFrame/s`: WGC frames delivered
- `Inference/s`: completed inferences on fresh ROI frames only
- `ConsumerTick/s`: latest-frame consumer loop cadence
- `Fresh/Reuse`: fresh frames consumed / consumer ticks with no new frame
- `FrameAge`: age of the input frame when inference began
- `Preprocess`, `Inference`, `Postprocess`: average stage times
- `Detections`, `TopScore`, `Provider`

The consumer uses a one-frame latest-value mailbox. It drops intermediate stale frames instead of building a queue. It does not run inference repeatedly on an unchanged image. Therefore unique-frame inference FPS cannot exceed the rate of new ROI frames actually delivered by WGC.

This V1.7 build is detection-only. It draws class IDs and confidence scores. It does not move the mouse, fire, read game memory, or bypass anti-cheat.
