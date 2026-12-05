# CSAssist V4.1.0 — B580 OpenVINO FP16 Throughput

V4.1.0 is a real performance-path change, not a rollback to V3.1.12.

## Default inference path

- **Backend:** OpenVINO GPU (official 2026.4.1 runtime)
- **Internal precision:** FP16 inference-precision hint; the external tensor remains FP32 to avoid an unnecessary host-side FP16 conversion.
- **Request count:** 2 independent InferRequests; OpenVINO uses THROUGHPUT performance mode.
- **Dispatch:** asynchronous callback pipeline; capture keeps producing latest frames while up to two inference requests are in flight.
- **Input:** HOST BGRA -> AVX2 NCHW preprocessing -> OpenVINO GPU. The D3D11/OpenCL remote bridge is not enabled by default.
- **DirectML:** retained as a selectable comparison backend. The DML1 GPU-input experiment remains opt-in because the supplied B580 320-input logs showed roughly 72 FPS, 11.5 ms mean inference and 17 ms mean result age, versus V3.1.12's roughly 122 FPS, 4 ms and 7.3 ms.

## Why the defaults changed

The supplied V4.0 logs were not using OpenVINO: they reported `Provider=DirectML DML1`, `PixelInput=GPU_REMOTE`, `GpuRemoteExecution=SYNC`, one inference worker and a per-frame `SynchronizeOutputs()`. The new profile activates the OpenVINO GPU FP16-hint and two-request throughput path already present in the source.

An upgrade from an untouched V4.0.3 DirectML default config migrates once to OpenVINO / 2 requests / async / low-throttle hint. Explicitly enabled DML GPU-input experiments and customized inference profiles are preserved.

## Additional optimization

The GPU CPU-sidecar no longer performs a full-rate readback just because crosshair detection is enabled but not calibrated. It only reads back for preview or a configured crosshair.

## Validation boundary

Windows CI verifies compilation, settings migration, native regression tests and desktop self-tests. It cannot validate B580 XMX utilization or guarantee a particular FPS. The runtime provider string and PERF fields now expose `OVExecutionPrecision`, `OVPerformanceMode`, `OVRequests` and `OVAsync`; use a fresh B580 log to confirm the actual runtime path and compare against the V3.1.12 baseline.

---

# CSAssist V4.0.2 — DirectML Legacy Performance Restore

The latest B580 performance log still showed the experimental path active: `Provider=DirectML DML1`, `PixelInput=GPU_REMOTE`, and `GpuRemoteExecution=SYNC`. This happened because V4.0.1 set the new-install default to off but did not migrate an existing saved opt-in.

V4.0.2 performs a one-time configuration migration: an old saved `dml_gpu_input=true` is reset to false, restoring the measured V3.1.12 path: WGC/DXGI capture → HOST BGRA → AVX2 preprocessing → ONNX Runtime DirectML legacy input. The experimental DML1 GPU-input option remains available only after the user explicitly re-enables and saves it.

The V3.1.12 B580 320-input log recorded approximately 118 inference FPS, 3.37 ms mean inference, and zero pending-frame overwrites. The DML1 GPU-input logs recorded materially slower inference and sustained pending-frame overwrites. These are historical measurements, not a claim that V4.0.2 has already passed a new B580 test. See [V4.0.2-Guide.md](V4.0.2-Guide.md).

---

# CSAssist V3.1.12 — Extreme persistent binding experiment

The existing application can opt into persistent input binding on its verified GPU bridge. Eight consecutive alternating startup patterns must match independent HOST outputs before the path is enabled. The original per-frame binding option remains the default. GPU bridge copies and D3D11/OpenCL completion guarantees remain in place; direct/shared queue modes from the standalone benchmark are not integrated. See V3.1.12-Guide.md. Windows build and hardware validation are separate.

# CSAssist V3.1.11 — per-request event synchronization

The GPU bridge uses an independent in-order OpenCL queue for each request and checks the release event before the consuming inference. The host wait remains blocking; this is not an end-to-end asynchronous pipeline. `CSASSIST_GPU_BRIDGE_SYNC=finish` selects the compatibility wait on the private queue. Failure quarantines the affected slot and attempts resource cleanup. Existing application functions and startup two-pattern validation remain unchanged. Hardware performance and driver correctness are not yet verified. See V3.1.11-Guide.md.

# CSAssist V3.1.10 — GPU bridge freshness and normal sessions

Each request owns a persistent OpenCL GPU buffer. D3D11 acquire/copy/release is explicit on every frame, with no CPU pixel readback in the regular inference path. This is GPU-to-GPU copying, not literal zero-copy. Startup tests two different patterns, comparing the device input and inference against HOST. Deep diagnostic sessions remain separate. Normal GUI sessions retain the existing device configuration and lightweight PERF logs. See V3.1.10-Guide.md.

# CSAssist V3.1.9 — verified OpenVINO RemoteTensor input and fail-closed fallback

V3.1.9 addresses the false-positive validation in V3.1.8. Startup now preserves the exact non-zero FP32 tensor produced by the D3D11 shader, verifies that the OpenVINO D3D buffer handle refers to the same COM resource, and reads the imported buffer through the shared OpenCL context using explicit D3D11 acquire/read/release synchronization. It compares every element against the D3D11 reference (1e-6 tolerance), then runs the same tensor through RemoteTensor and HOST input paths and compares their outputs (1e-3 tolerance). A failed check disables only the RemoteTensor path and falls back to OpenVINO GPU host input; it does not silently run on unverified remote data or switch to DirectML. Runtime sampled diagnostics use the same explicit interop readback and fail closed on a mismatch. See V3.1.9-Guide.md. Windows CI validates compilation and regression tests; actual Intel Arc B580 driver behavior still requires a hardware run.

# CSAssist V3.1.8 — RemoteTensor input readback experiment

V3.1.8 added sampled RemoteTensor::copy_to() comparison but its validation treated any finite element pairs as valid and did not prove the imported resource identity or the same-input inference result. V3.1.9 replaces that weak check with explicit OpenCL/D3D11 resource validation and fail-closed startup verification.


# CSAssist V3.1.7 — GPU Remote diagnostic and paired host comparison

Adds opt-in sampled diagnostics for the OpenVINO D3D11 Remote Tensor path. It reads back the exact captured BGRA ROI and GPU-generated NCHW tensor on sampled frames, compares GPU preprocessing with the CPU reference, then runs a same-frame OpenVINO host-input comparison after the remote result completes. The diagnostic mode forces fixed read-only operation and disables preview so it cannot send device output or create the usual CPU preview sidecar. See the V3.1.7 guide. Start it with Host/Run_GPU_Remote_Diagnostic.bat. CI validates the readback/self-comparison path on D3D11 WARP and the output-comparison math; Intel Arc runtime behavior still requires a hardware run.

# CSAssist V3.1.6 — remote input compatibility

Remote input defaults to explicit per-frame binding and synchronous execution; callback mode remains optional. See V3.1.6-Guide.md. Intel Arc hardware verification pending.

# CSAssist V3.1.5 — GPU state reuse and diagnostic timing

Adds optional D3D11 timestamp and OpenVINO operation profiling, capture lock/Flush and GPU submission timing, and reusable constant/input binding state. Hardware latency has not been established. See [V3.1.5 guide](V3.1.5-Guide.md).

# CSAssist V3.1.4 — scheduling diagnostics and notification isolation

Adds split async notification channels, optional above-normal thread priority and per-window host-side timing distributions. Original request ownership, GPU synchronization and device-output code remain unchanged. See [V3.1.4 guide](V3.1.4-Guide.md). CI does not establish hardware latency.

# CSAssist V3.1.3 — capture performance

Adds optional D3D11 Fence event synchronization, persistent per-texture SRV reuse and DuplicateOutput1 BGRA8 probing. Existing CPU paths, control modules and device safety behavior remain intact. See [V3.1.3 guide](V3.1.3-Guide.md). Hardware performance is not established by CI.

# CSAssist V3.1.2 — integrated capture and input options

Based on V3.1.1 and V2.5.1. GPU remote input is selectable from the desktop console, and physical motion masking remains an opt-in device feature with firmware lease checks. See [V3.1.2 guide](V3.1.2-Guide.md).

# CSAssist V3.1.1 — read-only GPU input experiment

See [V3.1.1 guide](V3.1.1-Guide.md) for the four-way comparison. Regular desktop operation retains the V3.1.0 host input path. Windows compilation and GPU validation are pending.

# CSAssist V3.1.0 — WGC / DXGI / GDI capture backends

Adds selectable DXGI Desktop Duplication and GDI BitBlt monitor capture. Existing WGC monitor and window modes remain the defaults. See [V3.1.0 guide](V3.1.0-Guide.md) for backend limitations, measurement semantics and Windows build instructions. The uploaded-source revision has passed portable tests only; the Windows build and hardware checks are pending.

# CSAssist V2.1.14 — selectable host output cap

Adds 100 Hz (default) and experimental 1000 Hz host write-start rate limits. Restart required. Neither is a measured device report rate. See [V2.1.14 guide](V2.1.14-Guide.md).

# CSAssist V2.1.13 — adaptive local practice

The isolated accessibility practice window now uses its generated rectangle's actual boundary without fixed-radius padding. See [V2.1.13 guide](V2.1.13-Guide.md).

# CSAssist V2.1.12 — local accessibility practice

Adds an isolated WPF practice window for right-button authorized local click/hold events with dwell and cooldown. It does not use external screen detection or inject operating-system input. See [V2.1.12 guide](V2.1.12-Guide.md).

# CSAssist V2.1.11 — dropout diagnostic reliability

Adds timer-driven diagnostic expiry, coherent per-result reports, monotonic input rejection, idempotent idle resets and host serial cancellation synchronization. See [V2.1.11 guide](V2.1.11-Guide.md).

# CSAssist V2.1.10 — detection dropout safety and diagnostics

Based on V2.1.9. Cancels pending direct-output control contributions on reset, zeros historical output telemetry and adds read-only missing-observation diagnostics. No movement is authorized by a missing detection. See [V2.1.10 guide](V2.1.10-Guide.md).

# CSAssist V2.1.4 — automatic model-size step limit and selectable V3 software latency

Based on the V2.1.0 original V3 controller branch. Adds a model-input-derived V3 step limit (2 × actual model input size) and automatic/manual software frame-age compensation. Automatic mode uses the rolling median of the latest 31 valid capture-to-control-start samples, requires 8 samples, and falls back to the manual value during warm-up. The original V3 controller equations are unchanged. See [V2.1.4 Guide](V2.1.4-Guide.md).

# CSAssist V1.47.4 — configurable crosshair sampling hotkey

Based on V1.47.3. Adds a configurable global hotkey for sampled-HSV crosshair calibration (default F8), with runtime INI hot-reload and collision checks against model-class hotkeys and the device-output hotkey. The 1.5-second sampling procedure is unchanged. Trajectory dx>0 continues to move right. See [V1.47.4 Guide](V1.47.4-Guide.md).

# CSAssist V1.47.3 — trajectory dx direction correction\n\nBased on V1.47.2. Reverses only the trajectory puzzle's horizontal JSON convention: dx > 0 moves right and dx < 0 moves left. dy, PID/prediction logic, class hotkeys, runtime snapshot behavior, and balanced MAKCU scheduling remain unchanged. The desktop preview uses the same mapping. See [V1.47.3 Guide](V1.47.3-Guide.md). Existing JSON files keep their structure but their horizontal meaning is reversed.\n\n# CSAssist V1.47.2 — per-class hotkeys, runtime trajectory updates and balanced fusion

V1.47.2 continues the V1.47.1 trajectory work and preserves the V1.43.1 PID / prediction parameter baseline. It adds independently configurable global hotkeys for the seven model classes. Hotkeys switch a class's participation in target selection at runtime; the YOLO model itself remains loaded and inference continues normally. Duplicate bindings, reserved application keys and conflicts with the device-output hotkey are rejected.

Trajectory JSON and scale changes remain saved as atomic versioned snapshots and load on the next fresh two-button chord. The MAKCU writer uses a bounded backpressured trajectory queue and a 1:1 round-robin scheduler that sends PID and trajectory moves as separate serial commands rather than adding opposing vectors.

See [V1.47.2 Guide](V1.47.2-Guide.md) for hotkey setup, runtime behavior, and build / test notes.

# CSAssist V1.47 — Trajectory Puzzle

Based on V1.43.1. Adds JSON trajectory import, independent playback rate and axis scaling, preview, hold-to-run two-button trigger, and separately cancellable contributions to the existing MAKCU writer. See [V1.47 guide](V1.47-Guide.md). Original PID and prediction equations are unchanged. Simultaneous contributions may alter the actual path; hardware behavior is not established by CI.

# CSAssist V1.43.1 — Adaptive Motion Control

Based on V1.43.0. Couples the robust target-motion observer to motion-aware PID smoothing, adds prompt confidence-gated reversal response, separates capture age from downstream output-delay compensation, and logs the components needed for controlled A/B validation. See [V1.43.1 guide](V1.43.1-Guide.md). The V1.43.0 baseline remains available on its original branch.

# V1.41.0 — OpenVINO external input precision A/B

FP32 remains the default; optional FP16 external tensor, fixed read-only A/B configuration, and desktop WGC interval control. See [V1.41.0 guide](V1.41.0-Guide.md).

# CSAssist V1.40.0 — End-to-end output timing, WGC cadence A/B and frame-rate-stable prediction

V1.40 is based on V1.39.0 and keeps the LEGACY_1271 capture/readback path, EVENT dispatch, one-request inference and existing output queue semantics. It adds QPC-based WGC frame timestamps, callback-delivery lag and frame-gap percentiles, host-side capture-to-MAKCU WriteFile timing, a selectable WGC MinUpdateInterval test value, and a time-normalized target-velocity EMA. The velocity filter preserves its previous response at 100 Hz; no default PID gains, smoothing, prediction horizon, WGC buffer count, model backend, or MAKCU queue behavior are changed. See [V1.40.0 guide](V1.40.0-Guide.md). This is a measurement and controlled-A/B build, not a claim that the user's B580 has already achieved single-digit latency.

# CSAssist V1.39.0 — Legacy capture A/B baseline

See [V1.39 guide](V1.39.0-Guide.md). Restores the V1.27.1 capture/readback path while retaining the V1.38 inference implementation. GPU remote input disabled; default maximum option uses unpaced dispatch; explicit limits still apply. Verify with read-only measurement on the target GPU.

# CSAssist V1.38.0 — D3D11 interop correction, V1.27.1 performance baseline and detection diagnostics

See [V1.38 guide](V1.38.0-Guide.md). Corrects the D3D11 remote-context API, restores neutral OpenVINO queue scheduling and synchronous inference as defaults (matching V1.27.1), fixes the legacy console's idle-FPS validation ceiling, and adds per-stage model-output diagnostics.

# CSAssist V1.36.0 — Diagnostics and reliability

See [V1.36 guide](V1.36.0-Guide.md). Standard Windows highestAvailable UAC manifest, permission diagnostics, read-only benchmark, config revision verification, non-overlapping result windows and persistent reports. Benchmark is not an input-control test.

# CSAssist V1.35.0 — Read-only performance measurement

See [V1.35 guide](V1.35.0-Guide.md). Timestamped measurement windows, diagnostics, software-only calibration inputs and quality checks. Physical device response is not inferred from software timings.

# CSAssist V1.34.0 — Offline calibration laboratory

See [V1.34 guide](V1.34.0-Guide.md). Offline bounded parameter search, independent simulated validation, optional external bench CSV identification, reports and draft profiles. No capture or device output during calibration.

# CSAssist V1.33.0 — D3D11 shared input, callback pipeline and calibrated INT8

See [V1.33 guide](V1.33.0-Guide.md). Includes a D3D11 Remote Tensor input path, bounded OpenVINO callback dispatcher/completion workers, and offline NNCF PTQ tool; GPU interoperability requires an actual Intel GPU.

# CSAssist V1.32.0 — Reliability and resource management

See [V1.32 guide](V1.32.0-Guide.md) and [module audit](V1.32.0-Audit.md) for changes, validation and limitations. V1.31 is retained for rollback.

# CSAssist V1.31.0 — Resource governor and frame pacing

See [V1.31.0 guide](V1.31.0-Guide.md) for new settings, validation and limitations.

# CSAssist V1.30.0 — WPF Desktop, Model Preflight and Diagnostics

New desktop launcher: `CSAssist.exe`. See [V1.30.0 guide](V1.30.0-Guide.md). The existing V1.29 inference backend is retained.

# CSAssist V1.29.0 — B580 Resource Control, 256/320/416 Profiles, HSV/RGB Crosshair

V1.28.0 is an incremental update built on V1.27.2. The native WGC capture, newest-frame mailbox, OpenVINO/DirectML backends, MAKCU serial queue and existing output path are retained.

## V1.28.0 changes

1. Host GUI lists all seven class IDs (BODY/HEAD/TEAMMATE/AI/TOOL/DOWN/FYB) with per-class enable, priority, box-relative X/Y aim point and confidence threshold.
2. `runtime_params.ini` is watched while inference is running. PID, class settings, ROI, crosshair enable and prediction parameters apply live after clicking **实时应用参数**; no inference restart is required.
3. PID adds timestamp-based bounded velocity extrapolation. It estimates motion from capture timestamps, accounts for observed frame age plus an extra latency budget, and clamps both prediction horizon and lead distance. It resets on target discontinuity and live configuration changes.
4. Crosshair calibration uses a smaller center-weighted sampling patch and accepts thinner antialiased strokes. Logs expose whether a sample is configured and its HSV values. Crosshair output remains fail-closed.
5. ONNX models with fixed FP32 input `[1,3,S,S]` (square S divisible by 8) and output `[1,N,6]` are supported. Preprocessing is sized dynamically; boxes are normalized back to the internal 416 coordinate system. The model must retain the seven-class ID mapping.
6. OpenVINO tries an FP16 inference precision hint and falls back to AUTO if unsupported. Single-request LATENCY mode remains the default.

**Model and backend changes still require restart** because the execution session is compiled at startup. PID/class/ROI/crosshair/prediction settings are live. ROI size controls the capture field of view; model input size controls most inference compute. A compatible 320x320 model can be faster than 416x416, but must be tested for accuracy.

See [`docs/V1.28.0_实时调参与性能优化指南.md`](docs/V1.28.0_实时调参与性能优化指南.md) for the detailed Chinese tuning guide.

---

# CSAssist V1.26 — Event-driven global hotkeys, adaptive PID and optional crosshair tracking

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

## V1.25 changes

1. Global input now supports mouse buttons and keyboard hotkeys through dedicated low-level hooks. A bounded SPSC queue plus event wakeup replaces the 1ms polling thread.
2. Hold and toggle activation modes are available through `--assist-hotkey-mode hold|toggle`.
3. PID derivative filtering and output smoothing are time-adaptive; conditional integration reduces windup under a configured max-step clamp.
4. UDP PID sender accepts an explicit crosshair origin while retaining the legacy center-origin overload.
5. Optional HSV/connected-component crosshair tracking is disabled by default. Enable with `--crosshair-enable`, then press the configured sampling hotkey (default F8) in the captured game to sample the reticle. The preview shows red screen center and cyan observed reticle. The tracker is fail-closed: no valid track means no control datagram.
6. Stale inference results no longer update the target lock state. PID history resets on class changes or large target jumps.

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


## V1.25 usage

Example: `WGCMonitorROI.exe --assist-arm --assist-hotkey mouse-right --assist-hotkey-mode hold --udp-ip 192.168.77.2 --udp-port 46792`.
Supported mouse hotkeys: `mouse-left`, `mouse-right`, `mouse-middle`, `mouse-x1`, `mouse-x2`. Supported keyboard hotkeys include `key-f1` through `key-f12`, `key-space`, `key-tab`, `key-shift`, `key-leftshift`, `key-ctrl`, `key-leftctrl`, `key-alt`, letters and digits. Chords use `+`, for example `key-ctrl+f9`, `key-ctrl+shift+f9`, or `key-alt+q`. The host GUI hotkey field is editable.

Crosshair tracking is opt-in. Use `--crosshair-enable`; press the configured sampling hotkey (default F8) for the 1.5-second color sample. Colored and achromatic reticles are supported, but highly similar scene colors may still cause false matches. Review `crosshair_hsv.dat` and the live preview overlay. When tracking is enabled but no valid reticle is found, UDP control output is suppressed rather than assuming screen center.

V1.25 is an experimental build. Keep V1.24 as a rollback option and compare the same game scene, ROI, backend and frame cap before judging latency or tracking stability.

## V1.25 runtime caveats

- The configured sample hotkey (default F8) samples candidate reticle color from the central 41x41 pixels of the ROI for 1.5 seconds. Calibrate while the reticle is near the ROI center and before recoil moves it away; after calibration the tracker follows off-center movement. If the reticle is already outside that patch during sampling, do not enable crosshair-relative output until a valid sample is acquired.
- Raw Input is now registered only when the selected mouse low-level hook fails. A working keyboard hook no longer depends on mouse Raw Input registration.
- Crosshair tracking is experimental and HSV matching can confuse similarly colored scene/UI elements. Verify the cyan observed-reticle overlay before enabling it for control.
## V1.26 MAKCU direct serial output

V1.26 adds a selectable output backend while preserving the V1.25 UDP path.

- UDP mode remains the default and is unchanged.
- MAKCU mode opens the USB2 CH343 COM port directly from the host PC. USB1 remains connected to the gaming PC and USB3 to the physical mouse.
- The serial backend probes 4,000,000 baud and then 115,200 baud in Auto mode. Explicit fixed-rate selection is available.
- Device identity is checked with `km.version()` before any movement command is accepted. If identity cannot be verified, startup fails closed and no movement command is sent.
- The backend disables command echo after identification, then sends relative movement using `km.move(x,y)\r\n`.
- A dedicated serial worker and a single bounded/coalescing relative-delta slot keep serial writes off the inference thread. Pending movement older than 40 ms is discarded rather than replayed late.
- The GUI exposes output mode, COM port and baud selection, plus a MAKCU connection test that does not issue mouse movement.
- Only one application may own USB2/COM at a time. Close MAKCU Toolkit, serial terminals and other COM clients before connecting CSAssist.
- Direct mode does not require the secondary PC or UDP receiver. The physical mouse remains connected to USB3; USB1 goes to the gaming PC; USB2 goes to the host running CSAssist.
- Actual hardware/firmware validation remains required. Auto detection is based on the official text identity response; firmware variants with non-standard replies may require a fixed baud selection or protocol adjustment.

Recommended first test: leave output mode at UDP until ready, then stop V1.25/V1.26 and the receiver, connect all three MAKCU ports as above, select MAKCU + Auto + the USB2 COM port, click Test Output Device, and only then start inference with the normal hotkey. Keep V1.25 available for rollback.

## V1.29.0 updates

- Restricts fixed ONNX input profiles to 256 / 320 / 416 and validates the selected profile against the model input shape.
- Adds Intel GPU OpenVINO queue priority and throttle hints with a fallback to default GPU properties if unsupported.
- Adds idle/active inference FPS caps (15/60 FPS defaults), applied through the live INI watcher while keeping a one-slot latest-frame mailbox.
- Adds sampled HSV, manual HSV range and manual RGB crosshair modes, including hue wrap, local connected-component clustering, and direct WGC BGRA processing without a full-frame BGR conversion buffer.
- Adds a reusable WGC readback frame-buffer pool.
- See `docs/V1.29.0_使用与调参指南.md` for setup, tuning, validation and known limitations.
