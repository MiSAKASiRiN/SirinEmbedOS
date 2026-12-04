# SirinLink 可选诊断目录

父项目可以通过共享协议提供设备描述、模型和信号的关联、来源健康状态。CDC1 和 ECM 的协议 TCP 使用相同消息。遥测值只发布到 Telemetry，诊断目录的信号对象引用其现有句柄。模型名称、资源引用、坐标系和绑定等业务字段放在父项目的 UTF-8 JSON 中。[公共接口](../../../Include/SirinEmbedOS/Services/SirinDiag.h)

## 注册

在 `SRNOS_ApplicationConfigure()` 内登记遥测，保存 SDK 返回的句柄。在 `sirin_link_setup` 中构造或完成初始化以下长期有效的对象，并将 `SRNOS_DiagRegister(reg, &catalog)` 的结果返回给调用者。以下为已有遥测句柄 `position_handle` 的注册片段。

```c
#include "SirinEmbedOS/Services/SirinDiag.h"

static const char device[] = "{\"model\":\"arm-v1\"}";
static const char joint[] = "{\"modelNode\":\"joint1\",\"property\":\"angle\"}";
static SRNOS_DiagObject objects[] = {
    {SRNOS_DIAG_DEVICE, 0, 0, device, sizeof(device) - 1},
    {SRNOS_DIAG_SIGNAL, 7, 0, joint, sizeof(joint) - 1}
};
static const SRNOS_DiagConfig catalog = {
    .revision = 1, .objects = objects, .count = 2
};

/* 在 sirin_link_setup 回调内，position_handle 已注册。 */
objects[1].signal = position_handle;
return SRNOS_DiagRegister(reg, &catalog);
```

对象按 `(kind, id)` 严格递增，种类为设备 0、来源 1、信号 2。设备 ID 为 0，其他 ID 非零。每个目录最多 65 个对象，每个 JSON 为 1～2048 字节。描述变化时更新非零 revision。重复键、失效句柄或过长描述会使注册失败。配置、对象数组、JSON 和回调在冻结后保持有效且只读。独立的 Telemetry 目录由 SDK 管理。需要健康状态时提供来源对象和 `status` 回调，在 HostComm 内复制有界快照。

## 服务 0x30

整数使用小端。下表的响应正文已去掉 V2 通用 status u16。主机可查询 INFO；未注册目录返回 UNSUPPORTED_SERVICE。有目录但省略健康回调时，INFO 的 hasStatus 为 0。

| 消息 | 请求 | 成功正文 |
|---|---|---|
| 0x01 INFO | 空 | revision u32、count u16、hasStatus u8 |
| 0x10 LIST | cursor u16、limit u8 | next u16、条数 u8，随后每项为 kind u8、id u32、Telemetry handle u16。非信号的 handle 为 0xffff，末页 next 为 0xffff |
| 0x11 READ | revision u32、kind u8、id u32、字节偏移 u16、最大长度 u16 | 总字节数 u16、起始偏移 u16、完整 JSON 的 CRC32 u32、片段。revision 变化返回 CONFLICT |
| 0x20 STATUS | 来源 ID u32 | 一份 128 字节状态记录 |
| 0x21 WATCH | 周期毫秒 u16、数量 u8、来源 ID u32 数组 | 空。最多 3 个不同来源，周期 1000～10000 ms，周期与数量均为零取消 |
| 0x22 UPDATE | 设备发送 EVENT | 与 STATUS 相同，始终走协议通道 |

LIST 或 READ 有下一页时设置 MORE。状态记录中 0、4 字节处为来源 ID 与序号（u32），8、16、24 为报告、最近接收、最近有效时刻（u64，微秒，未知为 UINT64_MAX）。32～35 为 health、rx_activity、decoder_state、selected_mode。36、40、42、44、48、52 分别为 flags u32、last_error u16、保留零 u16、queue_depth_bytes u32、stream_generation u32、counter_valid_mask u32。从偏移 56 开始按公共头定义的顺序写入 9 个 u64 计数，未声明有效的项填零。协议会话结束时清除监视。元信息占用 3 个 handler，启用健康状态后共占 5 个 handler 和一个发送主题。
