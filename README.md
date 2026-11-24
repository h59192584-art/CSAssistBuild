# CSAssist V1.24 — Stable global input, target selection and zero-suppressed UDP

Windows 11 x64 detection prototype for Intel Arc: Windows Graphics Capture (WGC), D3D11 ROI crop,
AVX2 preprocessing, OpenVINO GPU inference, and automatic per-second performance logs.

## Why V1.15

The user's controlled test showed that limiting the game to 120 FPS raised OpenVINO throughput from
about 35–50/s to about 60–70/s. This strongly suggests that sharing GPU resources with game rendering
matters, but does not by itself prove the exact GPU bottleneck.

The user also supplied C++ screenshot projects. The useful WGC idea in the high-performance capture
source was a small frame-pool depth (it used one buffer), but its readback path busy-waits on D3D11
queries. V1.15 borrows the configurable frame-pool-depth experiment, NOT its busy-wait loop.
DXGI Desktop Duplication is intentionally not added; WGC remains the capture API.

## V1.15 changes

1. Event-driven dispatch (--dispatch event): when an ROI readback completes, it directly notifies
   the inference worker. It removes the fixed 180 Hz polling scheduler from that mode.
2. V1.14 polling baseline (--dispatch poll): retains the original 180 Hz scheduler for a fair A/B
   comparison.
3. Shared immutable ROI frames: preview and inference now share the same read-only frame buffer
   rather than copying the entire BGRA ROI at each handoff.
4. Configurable WGC frame-pool depth (--wgc-buffers 1|2|3): tests WGC buffering independently.
   The separate D3D11 staging/readback ring remains 3 slots in all tests.
5. Dispatch wait diagnostics: adds DispatchWaitP50/P95/Max, measuring time from publishing a
   completed ROI to the inference worker starting it.
6. Logs DispatchMode, WGCBufferCount, WGCSubmitAvg, and CallbackWorkAvg.
7. Retains the V1.14 monitor/window capture selector, V1.13 OpenVINO single/dual requests, newest-frame
   mailbox, stale-result protection, preview exclusion, and 416x416 input.

## What each test isolates

- POLL-180Hz + 3 buffers vs EVENT + 3 buffers: tests whether removing fixed-rate polling and its
  frame handoff reduces delay or improves throughput.
- EVENT + 1/2/3 buffers: tests whether WGC frame-pool depth changes frame delivery, readback rate,
  or image age. It does NOT change the separate 3-slot D3D11 staging ring.
- EVENT + 3 buffers + NoPreview: optional test to isolate GDI preview drawing.
- 2-request mode is optional; first complete the single-request tests because parallel inference may
  compete with game rendering.

## Download / installation

The CI artifact contains the compiled executable and runtime DLLs. For a complete user package,
copy the existing cs1.6-26s-416-fp16.onnx next to WGCMonitorROI.exe; the model is private and
not committed to the repository. The distributed complete ZIP includes the model and a Chinese guide.

No Python, Visual Studio, or manual compilation is required.

## Recommended test order

Keep the game at 120 FPS cap for every test, with the same game scene, resolution, ROI 416,
OpenVINO backend, one inference request, and preview enabled. Close each program before starting
the next. Run each for 45–60 seconds.

1. Run_Monitor_Poll3_1Req.bat — original 180 Hz polling, 3 WGC buffers.
2. Run_Monitor_Event3_1Req.bat — event-driven, 3 WGC buffers.
3. Run_Monitor_Event2_1Req.bat — event-driven, 2 WGC buffers.
4. Run_Monitor_Event1_1Req.bat — event-driven, 1 WGC buffer.

Only if useful, also test:
- Run_Monitor_Event3_NoPreview_1Req.bat
- Run_Monitor_Event3_2Req.bat
- Run_Window_Event3_1Req.bat (process name is configured as DeltaForceClient-Win64-Shipping.exe)
- Run_DirectML_Monitor_Poll3.bat

## Metrics to send back

Each run writes a timestamped logs/perf_*.txt file. Send all four primary logs.

- Inference/s: completed model inferences per second
- InferenceP50/P95/P99/Max: wall-clock inference duration
- DispatchWaitP50/P95/Max: wait between completed readback publication and inference start
- WGCFrame/s, Readback/s: capture and readback throughput
- InferInputAge, InferEndAge: frame age at inference start and completion
- ReadbackAge, WGCSubmitAvg, CallbackWorkAvg: capture pipeline costs
- PendingOverwrite/s: stale pending frames overwritten
- DispatchMode, WGCBufferCount: confirms the intended test configuration
- ForegroundExe: confirms the game process is in front

Interpretation:
- If EVENT lowers DispatchWait but Inference/s is unchanged, the scheduler handoff was not the throughput bottleneck.
- If EVENT raises Inference/s or lowers InferEndAge, the old 180 Hz poll/copy handoff was costing time.
- If 1 buffer improves age but lowers Readback/s, it is trading buffering for freshness.
- If 3 buffers gives highest Readback/s but older frames, the optimal choice depends on end-to-end age.
- Compare Inference/s together with P95/P99 and InferEndAge; do not select by throughput alone.

## V1.24 changes

1. Global right-button state now comes from one authoritative source at a time. WH_MOUSE_LL runs on
   a dedicated message-loop thread; its callback only stores an atomic button state and immediately
   calls CallNextHookEx. Raw Input (RIDEV_INPUTSINK) is the fallback only when the hook cannot be
   installed or the hook thread exits. The previous 2 ms GetAsyncKeyState control poll is removed.
2. The control sender no longer emits zero-delta heartbeat packets. It sends only when the right
   button is held, a fresh enabled body/head target exists, and the quantized PID output is non-zero.
   Missing, stale, or zero movement conditions reset the controller and suppress the datagram.
3. PID max-step is optional: 0 means no user-configured step clamp. The wire format remains signed
   16-bit bounded (±32767) to keep the receiver and device command range well-defined.
4. Independent head (class 1) and body (class 0) toggles and priorities are available. Lower priority
   number wins; within the same class/priority, the selector prefers the previous spatial track for
   up to 180 ms to reduce target switching.
5. PID fractional residual accumulation prevents sub-pixel outputs from being lost forever; output
   smoothing remains adjustable.
6. Receiver validation no longer applies the old ±30 movement cap. Zero datagrams are counted but
   never written to the serial device.
7. Windows CI runs a loopback regression test verifying zero-packet suppression, non-zero CSCTRL2
   delivery, and optional max-step behavior. It also syntax-checks both PowerShell GUI scripts.

The host and receiver GUI scripts, default configuration, C++ sources, tests and workflow are all
tracked in this repository. The ONNX model remains private and is not committed.

This remains local accessibility software for the user's own offline/BOT test environment. It does
not auto-fire, inspect game memory, or bypass anti-cheat.
