# 超级电容 CAN 适配

公共头为 `SirinEmbedOS/Devices/Supercapacitor/Supercapacitor.hpp`，使用 `SRNOS::Devices::SupCap`、`SupCapState` 和 `SupCapTxCommand`。ID 默认值由 `SRNOS_SUPCAP_TX_STD_ID` / `SRNOS_SUPCAP_RX_STD_ID` 定义。

父项目持有对象，在配置阶段接入 Classic CAN Router，并明确设置使能、功率和能量预算；不要在全局构造函数中注册。以下示例注册周期为 10 ms，保持电容输出与无线输出关闭：

```cpp
#include "SirinEmbedOS/Devices/Supercapacitor/Supercapacitor.hpp"
static SRNOS::Devices::SupCap capacitor;

int register_capacitor() { // 由 ApplicationConfigure 调用并检查返回值
    capacitor.set_enable_supcap(false);
    capacitor.set_enable_wireless(false);
    return SRNOS::Devices::SupCap_AttachCan(1, &capacitor, 10);
}
bool read_capacitor(SRNOS::Devices::SupCapState& out) {
    return capacitor.snapshot(out);
}
```

对象生命周期须覆盖路由使用期。一次性复位使用 `request_reset_once()`，由 adapter 发送成功确认后消费；应用不得把软件接纳等同于设备已经完成复位。原始功率/能量值的缩放遵循实际协议，控制任务根据新鲜反馈决定是否使能。

## SUPCAP-V3-METER 2

每块电流计按自身配置发送标准 CAN FD+BRS，主控在启动时指定匹配的 SID，长度为 16 B，仲裁段 1 Mbit/s、数据段 5 Mbit/s。使用独立的只读对象，不发送 DCDC 或无线控制命令。

以下片段放在父项目。先在 `SRNOS_ApplicationConfigure` 配置本地 FD 控制器，如与 RouterLink 共线，先调用 `SRNOS_CANRouterLinkConfigure`。然后调用 `register_meter()` 并检查结果。对象需覆盖整个接收期。

```cpp
#include <SirinEmbedOS/Devices/Supercapacitor/SupCapV3Meter.hpp>

static SRNOS::Devices::SupCapV3Meter meter{0x6a0u, 4u};
static SRNOS::Devices::SupCapV3Meter second{0x6a1u, 4u};

bool register_meter() {
    using SRNOS::Devices::SupCapV3Meter_AttachCan;
    return SupCapV3Meter_AttachCan(SRNOS_CAN_CH_NTFDCAN3, &meter) == SRNOS_CANFD_OK &&
           SupCapV3Meter_AttachCan(SRNOS_CAN_CH_NTFDCAN3, &second) == SRNOS_CANFD_OK;
}

bool read_iref(int32_t& ma) {
    SRNOS::Devices::SupCapV3MeterState sample{};
    if (!meter.snapshot(sample) || (sample.invalid_mask & 1u)) return false;
    ma = sample.iref_ma;
    return true;
}
```

双参数构造为 `SupCapV3Meter(id, offline_ms)`。无参数使用 0x6A0 和 4 ms，单参数仍仅表示超时毫秒数。对象的 `status_id` 只读。标准 ID 大于 0x7FF 返回 INVALID。RouterLink 上的 0x620、0x621 返回 RESERVED，同 ID 不同对象或第三个绑定返回 FULL，冻结后返回 FROZEN。每个对象各自维护序号、计数、时钟和有效性。

普通 FD 通道使用精确 ID 订阅。RouterLink 通道最多绑定两个电流计对象，共线接收由各端独立注册。注册后合格帧在本地 RX 任务中解析，不经过板间队列，也不要求 RouterLink 握手完成。未注册的一端仍按原逻辑统计陌生 ID。勿对同一对象混用多个输入源。

任务调用 `snapshot` 时复制最近一次样本。未收帧或帧龄超过构造参数（默认 4 ms）返回 false，保留旧值用于诊断。在线只反映接收新鲜度。使用测量值前还需检查对应的无效位。

| 字节 | 状态字段 | 说明 |
| --- | --- | --- |
| 0–7 | `iref_ma`、`ir_ma`、`ic_ma`、`iwls_ma` | 有符号小端，10 mA/码，输出 mA。IWLS 正方向为 CN6 至 CN4 |
| 8–11 | `vr_mv`、`vc_mv` | 无符号小端，输出 mV |
| 12–13 | `iwls_raw` | 原始 ADC 码，0～4095 |
| 14 | `invalid_mask`、`iwls_estimate`、`default_calibration` | 位 0～5 依次对应上面六路，位 6 表示 IWLS 借用 IR 系数，位 7 表示默认标定 |
| 15 | `sequence` | 原始 8 位循环序号 |

无效通道置零。电流保留码 `0x8000` 和电压保留码 `0xFFFF` 也会置相应无效位。原始 ADC 码越界、ID、长度或格式不符时整帧拒收，允许 ESI。每次接受更新 `last_rx_ms`、`last_rx_us`（本地 RX 任务取时的低 32 位，不代表 ADC 转换时刻）和 `rx_count`，不按序号去重。
