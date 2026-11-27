# GPU Vision Lab v0.2 — standalone synthetic-image research
Independent Windows x64 application. It generates its own RGBA color textures on a B580, imports them into OpenCL via the D3D11 sharing extension, runs a GPU image packing kernel, binds the resulting GPU buffer to an OpenVINO RemoteTensor, and executes a tiny synthetic RGB-mean model on the shared in-order command queue. It checks the result against a CPU reference every frame. No desktop or game capture, external model loading, target detection, mouse/keyboard output, serial or network control. No changes to the original application.

## Usage
Run GpuVisionLab.exe from the packaged folder, or use Run.bat. Default 200 measured frames, 30 warm-up frames. The CSV records host submit and validated completion duration. The app selects a DXGI B580 and the corresponding OpenCL interop device; it fails explicitly rather than silently using a CPU or other GPU. If the driver does not support the interop format or shared queue, it reports an error. No unverified fallback.

## Design
One request and one buffer; the next texture clear is performed only after the previous release and inference have completed. Interop user synchronization is false so Acquire/Release provides API synchronization. A barrier precedes inference submission. No intermediate CPU image readback. Only three output floats are read. The kernel does nearest-neighbor resize and RGB planar packing; normalized RGBA input is read directly. Uniform generated colors verify channel order, value scaling and frame identity, not full spatial resampling. This is a proof of interface correctness, not a game-specific performance measurement or a claim that the driver performs zero physical copies.

## Build
Windows x64, MSVC, CMake, Khronos OpenCL SDK via vcpkg (opencl:x64-windows), OpenVINO C++ runtime. Configure with -DOpenVINO_DIR pointing to the OpenVINOConfig.cmake directory and -DCMAKE_TOOLCHAIN_FILE pointing to vcpkg/scripts/buildsystems/vcpkg.cmake. CI performs CPU-only self-test; a GPU hardware execution is not available in the hosted runner. A Windows build does not prove physical B580 interoperability. Requires Intel GPU driver with OpenCL support.

Docs:
https://docs.openvino.ai/2026/openvino-workflow/running-inference/inference-devices-and-modes/gpu-device/remote-tensor-api-gpu-plugin.html
https://registry.khronos.org/OpenCL/specs/unified/refpages/man/html/cl_khr_d3d11_sharing.html
