# V5.0.2-dev — 独立 OpenVINO 异步执行实验

基于已经通过 Windows CI 的 V5.0.1 修复提交 7967dff7a3118cc4c217323297924dbe63c0163f。
本实验不改变原程序的采集、RemoteTensor、鼠标、控制、设备输出和推理调度链路；独立使用人工张量验证 OpenVINO 请求池，避免把未验证方案投入正常程序。

## 设计

- OpenVINO C++ Runtime。每个请求拥有独立输入 Tensor；创建时绑定一次。
- 预分配两个输入图案及请求状态、计时记录；每次重新使用请求时交替输入。
- 回调只记录完成时间与异常，通知消费者。没有提交顺序阻塞；处理任意已完成请求。
- 不在回调中持有 OpenVINO 对象强引用；收到完成通知后 wait 以安全结束生命周期，再复用请求。
- 同一编译模型同步/异步对照；每次输出都检查对应的同步参考值，支持 FP32 和 FP16。
- LATENCY / THROUGHPUT 提示独立选择。auto 查询官方推荐 Request 数并限制为 1..16，另有宿主内存上限。推荐值可能高于上限，报告显示原值及选用值。
- 输出每秒样本数、P50/P95/P99 请求时延、P95 提交耗时和回调至消费者耗时。
- 吞吐测量含输入内存复制、等待、数值验证等宿主开销；请求时延为提交至同步返回或异步回调，不是 GPU 核函数的单独时间。两个模式各自预热。固定顺序运行可能受到温度或频率漂移影响；多轮独立测试才能判断收益。
- 若参考输出无法区分两个输入，报告 reference_patterns_distinct=0；此时不能证明输入新鲜度。

## 运行

解压独立实验包。CPU 自检：

    OpenVinoAsyncLab.exe --self-test

对一般离线静态模型执行同一编译配置下的同步和异步数值对照：

    OpenVinoAsyncLab.exe model.xml CPU latency 2 200

工具支持 ONNX / IR，一个静态浮点输入及输出；设备选择 CPU/GPU/GPU.0。所有输入由工具内部生成；无采集、无控制或网络接口。
CPU 自检使用合成图的 FP32/FP16 输出及 1/2/4 请求。CI 仅确认 CPU 数值一致性和请求生命周期，不能证明 Arc B580 性能或 GPU 驱动行为。

## 官方依据

- https://docs.openvino.ai/2026/openvino-workflow/running-inference/inference-request.html
- https://docs.openvino.ai/2026/openvino-workflow/running-inference/optimize-inference/optimizing-throughput.html
- https://docs.openvino.ai/2026/openvino-workflow/running-inference/optimize-inference/general-optimizations.html
- https://docs.openvino.ai/2026/openvino-workflow/running-inference/inference-devices-and-modes/gpu-device/remote-tensor-api-gpu-plugin.html
- https://docs.openvino.ai/2026/openvino-workflow/running-inference/inference-devices-and-modes/gpu-device.html

共享 OpenCL queue 可由 barrier 建立依赖，但官方限制同一共享 queue 编译模型仅单 stream，部分算子可能阻塞 start_async。因此未把不同队列之间的主机同步直接删掉，也未宣称实现了零复制。
