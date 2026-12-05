# V4.0 DML interop lab (standalone)
Based on v3.1.12, ORT-DML 1.22.0 and DirectML 1.15.4. This is an independent offline synthetic arithmetic test, not a replacement of the existing application inference backend. It does not capture a game or desktop, or send input or device output.

Run from the Windows build directory: `dml_interop_lab.exe synthetic.onnx`. Requires a B580. The bundled model implements Y=X+2. The GPU generates 20 different inputs, a D3D12 resource is bound once, and outputs are checked against the analytic reference. Host readback is intentional for correctness testing. Build success is not hardware validation. No performance improvement is claimed.
