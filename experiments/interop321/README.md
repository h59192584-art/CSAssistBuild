# V3.2.2 Interop Lab (based on V3.1.12)
独立合成数据互操作实验。不是正常应用的新版本；没有改动现有采集、推理或设备控制代码。三项使用同一大小的 FP32 合成数据，逐轮唯一图案校验。
 
## 构建
Windows x64、VS2022、OpenVINO 2026.4.1 C++ SDK、Khronos OpenCL headers / C++ headers / import lib。Level Zero 模式额外需 ze_api.h；运行时需可信 DLL 搜索目录中的 ze_loader.dll 及 Intel GPU 驱动。
```powershell
cmake -S experiments/interop321 -B lab-build -G "Visual Studio 17 2022" -A x64 -DOpenVINO_DIR="C:/sdk/openvino/runtime/cmake" -DOPENCL_HEADERS_DIR="C:/sdk/OpenCL-Headers" -DOPENCL_CPP_INCLUDE_DIR="C:/sdk/OpenCL-CLHPP/include" -DOPENCL_LIBRARY="C:/sdk/OpenCL.lib" -DLEVEL_ZERO_HEADERS_DIR="C:/sdk/level-zero/include"
cmake --build lab-build --config Release
```
运行前加载 OpenVINO SDK 环境，确认 Intel GPU 驱动与 DLL 搜索路径。命令四个参数依次为模式、DXGI 适配器序号、FP32 元素数、交替轮数。元素数为 16384 的整数倍，16384 至 4194304；轮数 2 至 128。适配器序号从 0 开始，以输出的型号核实 B580，不接受软件适配器。
```powershell
.\lab-build\Release\InteropLab322.exe d3d11 0 65536 8
.\lab-build\Release\InteropLab322.exe d3d12 0 65536 8
.\lab-build\Release\InteropLab322.exe levelzero 0 65536 8
```
- d3d11: D3D11 Buffer -> D3DContext remote tensor -> synthetic OpenVINO Add model. Query completion before infer; input is uploaded synthetic data, no capture.
- d3d12: D3D12 DEFAULT shared committed buffer, NT handle -> OpenVINO SharedBufferHandle -> synthetic Add model. Explicit fence completion before inference; no direct Level Zero USM binding. May fail if SDK/plugin/driver does not support this handle in the D3D context.
- levelzero: D3D12 shared buffer -> matching Level Zero LUID -> zeMemAllocDevice external import -> diagnostic host readback, only tests memory import. Does NOT run a model or prove SYCL/OpenVINO device pointer interoperability.
No fallback to CPU or alternate mode; errors have nonzero exit code. PASS means only that specific synthetic A/B test passed. The synthetic producer intentionally uploads data; output comparison intentionally reads data. No assertion of actual zero-copy end-to-end capture or latency reduction. CI runs host-only negative validation tests; real B580 tests remain necessary.
References: https://docs.openvino.ai/2026/openvino-workflow/running-inference/inference-devices-and-modes/gpu-device/remote-tensor-api-gpu-plugin.html ; https://oneapi-src.github.io/level-zero-spec/level-zero/latest/core/api/apis/mem.html ; https://learn.microsoft.com/windows/win32/api/d3d12/nf-d3d12-id3d12device-createsharedhandle

## V3.2.2 新增诊断
```powershell
.\lab-build\Release\InteropLab322.exe --self-test
.\lab-build\Release\InteropLab322.exe --list-adapters
```
自检不调用 GPU；检查正确值、陈旧数据、NaN、局部损坏和非法参数。显卡枚举显示 DXGI 序号、型号及 LUID。D3D12 围栏事件后重新检查完成值；Level Zero 诊断输出先填入 NaN，防止未完整复制却误通过。仍为串行合成数据实验，不实现 WGC 捕获、融合预处理或真实模型端到端零拷贝；不测量性能提升。构建预发行包仅包含实验 EXE 及说明，需要 OpenVINO SDK 运行时及驱动，不包含正常应用。
