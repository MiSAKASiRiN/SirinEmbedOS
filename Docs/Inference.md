# 接入 ST Edge AI 推理

以下片段用于 STM32H723 父项目，工具链使用 Cortex-M7 硬浮点 ABI。由应用保存 ST 生成的网络、权重及许可，SDK 不分发 ST 运行库。未注册模型的工程不查找 ST 安装目录。

## 构建

先用 `sirinos_add_firmware` 建立固件目标，再按生成文件的前缀和单样本元素数注册模型。示例使用 `network.c`、`network.h`、`network_data.c`、`network_data.h` 和生成代码引用的其他头文件。

```cmake
sirinos_add_ai_model(${PROJECT_NAME} NAME Actor SOURCE App/Generated
    MODEL network INPUTS 35 OUTPUTS 6)
```

`SOURCE` 相对调用方目录。每个模型需要独立的 C 前缀和 C++ 名称。通过 CMake 缓存变量或环境变量 `STEDGEAI_ROOT` 指定包含 `Middlewares/ST/AI` 的安装根目录。配置时从生成代码读取工具、API 和运行库版本，核对头文件并选择对应的 STM32H7 GCC 静态库。应用只需包含生成的模型描述头。支持范围见[模型与时序](../Source/Algorithms/Inference/README.md)。

## 在任务中运行

以下是一个任务内的调用片段。正式使用时在任务 init 调用一次模型 init，在每次 step 中调用 run，在 cleanup 中调用 deinit 并检查其返回值。

```cpp
#include <SirinEmbedOS/Models/Actor.hpp>

int32_t predict_once(const std::array<float, 35> &x, std::array<float, 6> &y)
{
    const auto &model = SRNOS::Inference::Actor;
    auto status = model.init();
    if (status == SRNOS::Inference::success) status = model.run(x, y);
    const auto cleanup = model.deinit();
    return status == SRNOS::Inference::success ? cleanup : status;
}
```

异步运行由应用使用[托管任务](../Source/Kernel/README.md)实现。启动列表里的工作线程用 `SRNOS_TASK_EVENT`、`event_mask=1` 和 `event_timeout_ms=SRNOS_WAIT_FOREVER`。应用放行后，生产者可通过 `SRNOS_ThreadGetConfigured("ActorTask", &worker)` 缓存句柄。按下列顺序交接单槽请求。

1. 生产者写入输入并调用 `timing.submit(sequence, SRNOS_TimeUs())`，用 release 发布 pending，再调用 `SRNOS_ThreadNotify(worker, 1)`。通知位会合并，不能用它代替请求队列。检查查找与通知的返回值。
2. 工作线程 acquire 读取 pending，在推理前后分别调用 `timing.begin(SRNOS_TimeUs())`、`timing.finish(SRNOS_TimeUs())`，写完结果后用 release 发布 done。
3. 生产者 acquire 读取 done，调用 `timing.consume(SRNOS_TimeUs(), success, stale)`，按应用规则处理结果再回收槽位。生产者可用 `timing.snapshot(copy)` 将统计复制到待发布的遥测包，按 `copy.last.sequence` 关联结果。取消统计不会中止正在执行的网络。取消后等原请求完成并丢弃结果，再复用缓冲区。

在启动前用 `SRNOS::Inference::Timing timing` 和长寿命的 `SRNOS::Inference::Statistics stats{}` 调用 `timing.bind(stats, 10000)`。示例的 10000 µs 只用于诊断计数，任务周期、超时及故障策略由应用指定。
