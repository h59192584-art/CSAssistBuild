# Portable regression tests

Run `bash tests/run_portable_tests.sh` on Linux/macOS with a C++20 compiler.

The small headers in `test_shims/` provide only the Windows/Winsock declarations needed by the
header-only unit tests. They do not emulate WGC, Win32 hooks, the actual UDP network stack, GPU
inference, or the Windows application. Passing these tests is not a substitute for the Windows/MSVC
build and two-PC runtime test.
The readback timing-window regression test validates percentile summaries and expiration of old stage samples. It does not emulate D3D11 GPU completion or WGC timing.
