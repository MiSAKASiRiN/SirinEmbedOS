# OMX-BATV2 电池板

[公共接口](../../../Include/SirinEmbedOS/Devices/OMXBatV2/OMXBatV2.hpp) 接受 Classic CAN 标准数据帧，默认 ID 为 `0x620`，DLC 必须为 8。板端使用 1 Mbit/s，每 250 ms 广播一次。适配器只订阅一个 ID，不发送指令，不创建任务。

## 挂载与读取

以下 C++17 片段展示在本地 CAN3 上挂载并读取电量。父工程从 `SRNOS_ApplicationConfigure` 调用 `configureBattery`，或把挂载语句并入已有的 `bind_channels` 回调。每个端点使用独立对象，对象须存活到路由停止使用它。

```cpp
#include <SirinEmbedOS/Devices/OMXBatV2/OMXBatV2.hpp>
#include <SirinEmbedOS/Kernel/System.h>
#include <SirinEmbedOS/Core/C/Fault.h>

static SRNOS::Devices::OMXBatV2 battery;

void configureBattery(SRNOS_SystemConfig* config) {
    config->can[2] = {SRNOS_CAN_MODE_CLASSIC, 1000000u, 0u, false};
    SRNOS_ASSERT(SRNOS::Devices::OMXBatV2_AttachCan(
        SRNOS_CAN_CH_NTFDCAN3, &battery) == 0);
}

bool readBatteryPercent(uint8_t& percent) {
    const auto s = battery.state();
    if (!s.online || !s.soc_valid) return false;
    percent = s.soc_percent;
    return true;
}
```

构造参数可指定另一个 11 位标准 ID。使用 `OMXBatV2_AttachCan` 和 `OMXBatV2_DetachCan` 时，0 表示成功，其他值为 CAN Router 返回的错误码。仅在启动配置冻结前挂载和卸载。已有通用装配代码也可以调用 `SRNOS_CANRouterAttachAdapter(ch, &battery, SRNOS::Devices::OMXBatV2_CanOps(), 0)`。MASTER 构建提供 RouterLink 的周期 RX 描述，反馈缺口立即标记离线，会话复位清空快照。

在任务中调用 `state()` 或 `snapshot(out)` 取得一致副本。`snapshot` 的返回值表示复制成功。首帧前 `online` 为假，`rx_count` 为 0。仅匹配的标准数据帧更新计数和 `last_rx_ms`，时间取自路由分发时的 `SRNOS_TimeMs()`。读取时若帧龄超过 1000 ms，`online` 变为假，下一帧恢复。可用 `set_offline_timeout(ms)` 调整阈值。按周期读取即可，无需调用 tick。

## 字段和有效性

字段按小端位号排列。测量无效时数值清零，相应的 `*_valid` 为假。超时后仍保留最后一帧，使用任一字段前先检查 `online`。电池 UART 离线会使电池电压、电流、电池温度和 SOC 无效，VOUT、MOS 温度和板端状态仍独立解码。UART 在线时也可能收到过期数据的无效码。

| 位 | 快照字段 | 编码与判定 |
| --- | --- | --- |
| 0–11 | `battery_mv`、`battery_voltage_valid` | 原码乘 10 mV，`0xFFF` 无效 |
| 12–23 | `output_mv`、`output_voltage_valid` | 原码乘 10 mV，`0xFFF` 无效 |
| 24–35 | `current_ma`、`current_valid` | 12 位补码乘 100 mA，`0x800` 无效 |
| 36–37 | `power_status` | `OMXBatV2PowerStatus` 的 0、1、2、3 依次为 `Fail`、`Ok`、`Off`、`ShutdownPending` |
| 38、39 | `pgd`、`switch_on` | PGD 高电平、开关开启。关机预告期间仍分别读取两位 |
| 40–47 | `battery_temp_c`、`battery_temp_valid` | 原码减 40 ℃，`0xFF` 无效 |
| 48–55 | `mos_temp_c`、`mos_temp_valid` | 原码减 40 ℃，`0xFF` 无效 |
| 56–62 | `soc_percent`、`soc_valid` | 0–100%，其余无效 |
| 63 | `uart_online` | 板端报告的电池 UART 在线位 |

[接入其他设备](../../../Docs/README.md) · [变更记录](CHANGELOG.md)
