# 模型与时序

[接入步骤](../../../Docs/Inference.md) · [模型接口](../../../Include/SirinEmbedOS/Algorithms/Inference/Model.hpp) · [时序接口](../../../Include/SirinEmbedOS/Algorithms/Inference/Timing.hpp)

## 模型

`SRNOS::Inference::Model<I,O>` 使用固定长度的 float 数组。适配器只支持 STAI 同步、单样本、单输入单输出 FP32、生成器预分配 I/O、一个激活区和无状态网络。编译时核对格式、容量和对齐。上下文静态放在 ITCM，激活区在 DTCM，两者按 32 字节对齐。检查最终 ELF 的段余量，尤其要扣除主栈。模型的 `info` 提供原始名称、生成签名和各缓冲区字节数。

每个模型实例由一个任务独占。首次 init 获取共享运行库并核对实际运行库版本，重复成功初始化不增加引用。run 复制输入，仅成功时覆盖输出。deinit 释放实例，最后一个使用者释放运行库。多个模型的生命周期由应用串行安排，共享运行库切换冲突返回 busy，需稍后重试。不要在中断里运行网络。应用负责预处理、后处理与控制策略。

成功返回 0，STAI 返回码原样保留。适配器返回 `not_ready`（−1）、`invalid_buffer`（−2）或 `busy`（−3）。只在成功时使用输出。

## 时序

`Timing` 可脱离 STAI 使用。所有时间点来自同一 64 位单调微秒时钟。单生产者、单工作线程、最多一个在途请求。两者之间由应用建立请求和结果的同步。仅生产者更新和读取 Statistics。由生产者调用 `timing.snapshot(out)` 复制统计，再通过队列或其他同步方式发布副本。未绑定时返回 false 并清零输出。工作线程只写起止时间，不直接更新统计。bind 在任务开始前执行并清零计数。

| last 字段 | 口径 |
|---|---|
| sequence / period_us | 请求序号与相邻提交间隔，首帧或取消后首帧间隔为零 |
| queue_delay_us | 提交至 begin，包含通知和调度 |
| execution_us | begin 至 finish，包含被抢占的时间 |
| result_delay_us | finish 至生产者取走结果 |
| latency_us | 提交至取走结果 |

时差饱和到 UINT32_MAX。四个 peak 字段记录已取走结果的各段及总延迟峰值。submitted 为成功登记数，completed 包含失败和过期的已取走结果。errors 计失败结果及带 failed 标志的取消。deadline_misses 计总延迟严格大于非零预算的结果和显式超时取消。stale_results 计应用判定过期的结果和超时取消。cancelled 为未取走即取消的请求数。overruns 计未完成时再次登记或显式上报的占槽冲突。计数器均为 uint32_t。
