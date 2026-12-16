# SystemMonitor

固定 H723 板低优先级监测，默认启用；不与 Indicators 共用线程。单个 4096 B 线程按配置采集 ADC 五参数，每秒分批读取一次线程统计。启动配置 `system_monitor_enabled` 冻结后不支持远程修改；禁用时不启动 ADC、不创建本线程，Fault 元数据及 DWT/调度 trace 仍保持。

模块启动预算与 worker 创建共用 4096 B 栈常量，启用时计入栈与 1024 B 的 TCB/TLS/分配余量，共 5 KiB；禁用时该项为零。Kernel 汇总预算，静态快照及 ADC/DMA 存储仍独立检查 map。

## 采样周期

父工程配置头中的 `SRNOS_MONITOR_ADC_PERIOD_MS` 可选 1000（默认）、10 或 1。默认和 10 ms 使用 Low 优先级，1 ms 使用 BelowNormal（16），高于网络线程（15）。1 ms 模式依赖平台的 1 kHz RTOS tick。快速模式按 tick 定期启动原有五通道一次性转换，ADC 时间戳取自 BDMA 完成回调。任务抢占可能引起抖动和漏采。HostComm 报告频率保持 1 Hz。

## 使用与数据合同

公共头为 `SirinEmbedOS/Services/SystemMonitor.h`。任务上下文调用 `SRNOS_SystemMonitorGetSnapshot()`、`SRNOS_SystemMonitorGetTask(slot, out)`；返回值表示参数/调用上下文合法，健康检查 `flags`、`valid_fields` 和 ADC `state`。返回独立副本，不借出内部指针。任务槽为 1..64；槽号与 generation 共同识别一次任务生命周期，CPU 第一次采样尚无基线。超过 3 秒的缓存清 CPU/ADC 有效位并标过期，旧数值仍保留。

```c
#include <stddef.h>
#include <SirinEmbedOS/Services/SystemMonitor.h>

bool read_mcu_temperature(float *temperature_c)
{
    SRNOS_SystemMonitorSnapshot s;
    if (temperature_c == NULL || !SRNOS_SystemMonitorGetSnapshot(&s) ||
        !(s.adc.valid_fields & SRNOS_MONITOR_TEMPERATURE_VALID)) return false;
    *temperature_c = s.adc.temperature_c;
    return true;
}
```

任务可用 `SRNOS_SystemMonitorGetADC(last_sequence + 1u, &adc)` 单独读取 ADC。首次可传 0。快速模式额外缓存上一次转换。若最新和上一次均为 READY 且请求命中上一次序号，返回上一次，否则返回最新状态。读取不消费记录，序号可重复、跳过或回绕。调用方按 `sequence` 和 `completed_us` 去重，并按业务时限检查年龄和有效位。线程汇总的 `sequence`、`updated_us` 独立于 ADC，不能用作 ADC 采样时间。

ADC 原始 rank 顺序为 PC0 电流、PC2_C 输入电压、MCU 温度、VREFINT、VBAT。物理量分别为 A、V、°C；时刻/时长为 µs，CPU 为 ppm（1,000,000=100%，1,000=0.1%）。VBAT 是 MCU 备份电源脚，非机器人动力电池电压。

换算采用用户确认的 TPS26600 IMON 对 RTN 11.8 kΩ、ADC 前串联 100 kΩ，以及电压上臂 100 kΩ/下臂 10 kΩ。电流 `I=Vadc/(78.4e-6*11800)=Vadc/0.92512`，串联保护电阻不计倍率；低于 50 mA 标 LOW_CURRENT，不对整个量程扣除 2 µA 典型偏置。输入电压倍率 11，VBAT 倍率 4。用 H723 12 位 VREFINT_CAL/TS_CAL1/TS_CAL2 和 3.3 V 出厂条件估算 VDDA，温度在 30/130°C 校准点间插值；不用通用 16 位温度宏。VREFINT 电压由同组校准估算，不能作为独立精度验收基准。满量程通道无效并标饱和；工厂校准非法/VDDA 超出 1.62..3.6 V 时撤销相应物理量有效位。保留原始数值供核对，硬件标称系数不等于仪表标定。

来源：[TI TPS2660 Rev.G §9.3.5.4](https://www.ti.com/lit/ds/symlink/tps2660.pdf)、[ST DS13313](https://www.st.com/resource/en/datasheet/stm32h723vg.pdf)、当前 Board ADC3 配置。电流高源阻抗的实际采样误差、VBAT 分压误差和模拟精度仍需仪表验证。

## 调度与故障

采样使用 BDMA 完成通知等待，转换超时 10 ms；判定使用回调时刻，不用低优先级线程恢复运行的时刻。ISR 仅写状态/时间并通知；浮点换算与快照发布在任务完成。故障保留上一次成功采集时间、序号和数值，清有效位。确认 ADC 和 DMA 均停止后才允许重试/复用缓冲区；停止失败进入 QUARANTINED，停止后续 ADC 操作，但继续任务统计。转换失败后的重试间隔至少一秒，不 Panic、不影响应用启动。首次校准及 HAL 停止过程可能有 HAL 内部有界硬件等待，始终可被高优先级任务/中断抢占。

线程按下一截止时间休眠，没有毫秒常驻轮询；逾期不补发积压采样。每批最多四个任务槽，默认模式批次间 osDelay(1)，快速模式每次采样循环最多处理一批；每槽只在短临界区内验证存活、读取 RTOS 状态/计数，句柄不逃出保护区。每轮跨越多次调度，因此任务数据不宣称同一瞬间的全局原子快照，各记录有自己的采样时间和实际窗口。

统计包含 CPU 比例、状态/优先级、切入/Ready 次数、最大运行片段/Ready 延迟。FreeRTOS 将 ISR 时间归入被中断任务，`runtime_us` 并非纯任务指令耗时；片段最大值是 switch-in 到 switch-out，不是一次控制循环耗时。Ready 延迟仅统计真正进入 Ready 的事件，不是周期抖动或全部抢占等待。DWT 32 位片段计数支持一次回绕，超过一个 CYCCNT 周期的未切换片段不保证准确；64 位累计运行时间独立维护。栈水位为 UINT16_MAX（未测量），默认不扫描栈；HostComm 也不再周期扫栈，栈溢出检测/Fault 保留。

监测输出自身 CPU、采样/快照最长临界区、最大唤醒延迟、跳过周期和槽位溢出计数。默认周期的 10 µs 临界区、0.1% 平均 CPU 是板端验收目标，不是静态代码已证明的保证。首次校准及故障恢复单列，不计稳定阶段平均值。

## 遥测发布与诊断

HostComm 独立编码最新快照，不由监测线程等 USB。流 0x0002 为 128 B ADC/系统记录；0x0001 为每秒最多四条 112 B 线程记录（每条包含系统汇总），64 槽最多 16 次报告轮转。参见 [协议与命令行](../../../Docs/SirinLink.md)。采样不依赖订阅，断线丢弃待发送旧报告，不回放积压。

## 托管循环快照

线程名为 `SRNOS_Monitor`，周期指标跟随 ADC 调度。任务副本中的 `cycle`，包含独立 sampled/window、生命周期编号、完成数、执行 min/mean/max、启动延迟、周期偏差、miss/skip 和 hook 诊断成本。读取时检查 ACTIVE/MEASURED/PERIODIC/JITTER_VALID/STALE/SATURATED；无周期的事件/相对等待线程不适用抖动。普通框架等待排除，step 内阻塞/抢占/ISR 计入墙钟。采样跨任务分批，不把轮转间隔当实际统计窗口。

HostComm 通过 0x0003 发布，每秒最多四条 112 B 最新循环明细，64 槽最多 16 秒轮转（连续订阅且链路正常时）；0x0001/0x0002 分别发布任务和 ADC 记录。循环统计开关独立于监测服务；Monitor 关闭时不发布/重置循环窗口，长期累计不是每秒报告，观测开销对照应同时明确两项配置。hook 成本估计和 CPU/临界区验收边界见 Kernel 与 Diagnostics/Runtime。

BDMA normal 模式完成后 HAL 将状态置 READY，但可能仍保留 CCR.EN；板级停止流程在 HAL 停止 ADC 后显式关闭专用 BDMA 通道，再读回 ADC/BDMA 均已停用，才允许复用缓冲。未降低停止确认条件。
每次结果只记录到 [CHANGELOG](CHANGELOG.md)，历史仪表对照和软件故障注入的适用范围见其中的证据链接。
