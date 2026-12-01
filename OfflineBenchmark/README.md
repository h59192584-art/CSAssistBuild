# V2.1.15 独立性能基准版

本次发布的是独立诊断工具，不是修改游戏控制链路后的新版主程序。主程序仍为 V2.1.14，不变更 WGC、推理调度、设备输出或控制器。工具不读取屏幕、不加载游戏识别模型、不发送输入。仅使用内置合成图像计算图验证 OpenVINO Tensor 复用，以及 CPU 线程交接延迟。

## 运行
解压 Windows x64 独立测试包，在解压目录打开 PowerShell：
```powershell
.\OfflineBenchmark.exe --device GPU --side 640 --samples 500 --csv gpu_idle.csv
```
同一命令另存为不同 CSV 可重复测量。可用 CPU 对照；若 GPU 初始化失败，检查 Intel 驱动及 OpenVINO GPU 插件，不自动回退以免误判。GPU 性能需要真实 B580 验证。

## 统计
合成图像为固定 FP32 输入，计算 ReLU 后各通道平均值，逐次检查结果。ABBA 顺序交替分配与复用，4个块，各10次预热，每模式2个块。每次记录输入复制、Tensor 设置（分配模式）和同步推理的合计耗时；不包含模型编译、结果校验及 CSV 写入。另记录10000次独立 CPU 线程交接耗时。报告逐样本 P50/P95/P99、均值、最大值、总体标准差。合成图不能代表 YOLO 推理或主程序端到端延迟。

## 依据
Doro 的 Yolo.cpp（https://github.com/3190525474/doro_git/blob/main/dml-onnx-aim/Yolo.cpp#L320-L345）使用预分配 Tensor。仅参考通用资源管理原则，未移植 DML、DXGI、瞄准或规避检测代码。此处为独立 OpenVINO 实现。

## 构建
使用官方 OpenVINO C++ runtime 及 Visual Studio 2022：
```powershell
cmake -S OfflineBenchmark -B bench-build -G "Visual Studio 17 2022" -A x64 -DOpenVINO_DIR="C:\path\to\openvino\runtime\cmake"
cmake --build bench-build --config Release
```
CI 使用 CPU 小图自测，Windows GPU 硬件结果未验证。
