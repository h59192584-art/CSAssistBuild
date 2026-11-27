# GPU Pipeline Lab 0.1 — 独立合成图像计算实验

本程序只生成固定的 1024×768 合成数组，进行两次整数图像运算；不捕获屏幕，不加载外部模型，不控制输入设备，不连接 CSAssist。比较中间数据经过主机往返和留在 GPU 中的两种通用计算模式。并非 CSAssist V1.45，不实现 OpenVINO RemoteTensor，也不声称真实零拷贝或实机游戏提速。

Windows x64：解压编译包，双击 Run.bat。需要已安装支持 OpenCL 的 GPU 驱动，不需要安装 OpenCL SDK。程序优先选择设备名含 B580 的 GPU，否则明确显示所选设备名称；不回退到 CPU。无 GPU 时退出并报告错误。

两组均使用同一个设备、同一组输入、同一计算和相同最终输出读取。先预热，每组运行 30 次，交替次序；逐次检查 CPU 参考值。输出 `gpu_pipeline_samples.csv`（覆盖当前目录中的同名文件）。P50/P95/P99 采用线性插值，30 个样本的 P99 仅供初步参考。OpenCL 事件执行耗时及提交到执行之间的耗时分别求和；不能把这些和直接从主机总耗时中相减来推断物理 GPU 排队。

源码构建：`cmake -S . -B build`，`cmake --build build --config Release`，`ctest --test-dir build -C Release --output-on-failure`。Linux 可直接运行附带的 Linux x86_64 可执行文件（环境兼容时），不是 Windows EXE。

本地验证：Linux x86_64 C++ 编译和 CPU 数值/统计自测通过；本环境没有 OpenCL 平台，GPU 执行及 B580 实测未验证。Windows 构建和硬件验证须另行区分。

技术文档：https://registry.khronos.org/OpenCL/specs/unified/refpages/man/html/clGetEventProfilingInfo.html
