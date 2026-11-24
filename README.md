# WGC Monitor ROI V1.17 — Right-button hold / nearest-center tracking

Windows 11 x64 accessibility prototype for Intel Arc: WGC ROI capture, D3D11 asynchronous readback,
AVX2 preprocessing, OpenVINO GPU inference, and optional UDP delivery of bounded relative mouse deltas
to a separately connected MAKCU-compatible receiver.

## V1.17 behavior

- Hold the RIGHT MOUSE BUTTON while the configured game process is the foreground window to
  enable continuous target tracking. Releasing the button resets both PID axes.
- The candidate selector considers only model classes 0 (body) and 1 (head). Other classes,
  including teammates, are ignored.
- Head and body candidates are compared together. The selected target is the candidate whose
  configured aim point is closest to the 416x416 ROI center. Confidence is used only as a tie-breaker.
- Preview draws a red marker and identifies the selected candidate as HEAD or BODY.
- Per-second performance logs include RMBHeld, GameFocused, TargetFound, TargetClass,
  TargetErrorXY, and ControlUpdates.
- The selected foreground process defaults to hl.exe (Counter-Strike 1.6). It can be changed in
  the host GUI. Tracking is disabled if a different process is foreground.
- The existing WGC event-dispatch pipeline, configurable WGC frame-pool depth, OpenVINO GPU,
  one-request inference, and UDP packet format are retained.

## Safety and operating scope

Use only in single-player or a private server where the server owner has explicitly authorized this
accessibility tool. No automatic firing, keyboard injection, game-memory reading, process injection,
or anti-cheat bypass is implemented. The receiver retains its independent manual arm switch and
packet validation. Keep the receiver in simulation mode until the local hardware and serial protocol
have been verified.

## Build and package

The GitHub Actions Windows x64 workflow builds the native executable and runtime package.
The full user package is assembled with the matching ONNX model, GUI PowerShell console, and the
same host UDP settings. The separate receiver package is unchanged from V1.16; it already supports
COM9 at 4,000,000 baud in the user's configuration.

## Existing performance pipeline

WGC capture -> D3D11 ROI readback -> latest-frame mailbox -> OpenVINO GPU inference -> target selector
-> bounded X/Y PID -> UDP CSCTRL1 packet -> receiver -> MAKCU-compatible serial command. The UDP
protocol and receiver arming behavior are unchanged.
