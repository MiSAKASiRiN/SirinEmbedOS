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

## 机器人描述与诊断快照

[RobotHealth.h](../../../Include/SirinEmbedOS/Services/RobotHealth.h) 是可选的只读扩展。控制许可、切换沿、控制源、故障判断和联锁始终由应用维护。SDK 只保留观测值，不写执行器，不发控制请求，不要求所有设备在线。已有标量和旧的目录遍历不变。

### 接入

父项目用 UTF-8 JSON 描述设备、总线地址、模型绑定和控制域。以下是最小描述。

~~~json
{
  "schema":1, "revision":1, "product":"example", "model":"platform",
  "control":"main", "calibration":"none", "telemetry":"none",
  "devices":[{"id":1, "key":"left", "name":"左轮", "type":"encoder",
              "bus":"CAN1", "address":"0x201", "timeout_ms":100,
              "requirement":"required", "node":"left_wheel", "binding":"1:1"}],
  "domains":[{"id":1, "key":"drive", "name":"底盘", "gates":["反馈及时"],
              "phases":{"0":"停止","1":"运行"}, "owners":{"0":"本地"},
              "reasons":["等待反馈"], "faults":{"1":"过热"}}]
}
~~~

C++17 父项目在创建固件 target 后引入以下片段。C11 可直接提供长期有效的 SRNOS_RobotProfile 和 JSON 字节串。

~~~cmake
include(SirinEmbedOS/CMake/RobotProfile.cmake)
sirinos_robot_profile(${PROJECT_NAME} Config/Robot.json)
~~~

配置期用 Python 3 生成 RobotProfile.hpp，固件只读 Flash。可选参数 inventory=路径 校验已有设备表的 ID 和 key 并沿用名称，bus.设备键=总线名 改写总线，variant=名字 仅保留 variants 包含该名称的设备和控制域。fixture=路径 嵌入模型标定 JSON。control、telemetry、calibration 可按构建配置覆盖，calibration=@fixture.字段名 从已嵌入的对象取值。外部输入也要加入 CMAKE_CONFIGURE_DEPENDS。每组稳定 ID 取 1 至 65535，线上槽位按最终数组从零编号。不能跨描述沿用槽号。node 关联重建模型，binding 关联资源包。requirement 取 required、optional 或 conditional，只负责解释设备预期。timeout_ms 为 0 表示状态来自服务或业务判断。

在设备描述中声明 "robot_health":1，调整目录 revision。把已有注册回调的返回值换成以下注册调用。下面的函数展示上报位置，需要应用提供 catalog、反馈、控制结果和已注册的源端口。

~~~cpp
#include "RobotProfile.hpp"
extern const SRNOS_DiagConfig catalog;
SRNOS_SirinLinkResult setup(SRNOS_SirinLinkRegistration *reg, void *) {
    return SRNOS_RobotRegister(reg, &catalog, &RobotProfile::profile);
}
void after_control(uint32_t now, bool online, bool seen, uint32_t last_rx, bool fresh, bool output) {
    using namespace SRNOS::Robot;
    Device(RobotProfile::devices::left, now, online, seen, last_rx);
    SRNOS_RobotDomain d{};
    Set(d, SRNOS_ROBOT_OUTPUT, output);
    d.gates[0] = Gate(fresh);
    d.inhibit = fresh ? 0 : 1;
    SRNOS_RobotReportDomain(RobotProfile::domains::drive, now, &d);
}
void monitor_20hz(uint16_t port, const uint8_t peer[4]) {
    SRNOS_RobotPublish(port, peer);
}
~~~

每个槽位由一个任务写入。使用 SRNOS_TimeMs()，每 100 ms 内至少上报一次，超过 150 ms 未更新的状态返回未知。已发生故障按域保留到复位。单个低优先级任务调用 Publish，源端口为零时仅更新读快照。固定缓冲区位于 ITCM 和 D2，发布与读取均不分配内存。线程栈和中断屏蔽时长需按实际构建在板上复核。没有接入本扩展的固件可按原方式使用 DiagRegister。

### 传输

- SirinLink 0x30 的 READ 0x11 复用原 revision、id=0、offset、limit 和 CRC32。保留 kind 0x80 读描述，最多 16384 字节，每页建议 470 字节。kind 0x81 读一次完整 464 字节快照，offset 必须为零。超过 250 ms 无发布时返回 NOT_FOUND。两种扩展均不加入 LIST 计数。
- 独立 UDP 目的端口 32107，声明 hf_ext=27HD.1.32107，可与其他扩展逗号拼接。20 Hz 每秒 19840 字节应用数据，满队列丢弃并计数。上位机按设备 UID、启动 ID、描述 CRC 和长度分组，按偏移收齐并校验 CRC32 后解释槽位。UDP 使用已有应用源端口。无需 SirinLink 会话。
- 断流、旧序号、启动切换、描述缺页或 CRC 不一致时客户端不能把上次输出当成实时结果。协议不提供远程使能或清故障操作。

### 27HD v1 字节布局

小端，数值默认无符号，浮点为 IEEE 754 binary32。TCP 返回 UDP 的前 464 字节，头内 size 始终等于 992。

| 偏移 | 数据 |
| --- | --- |
| 0 | ASCII 27HD，u16 version=1，u16 size=992，u32 sequence，u32 profile_crc |
| 16 | u64 boot，u64 sampled_us，u32 ms，u32 valid |
| 40 | u32 busy_ppm、heap_free、heap_min，f32 voltage_v、temperature_c，u32 can_drops、uart_errors、udp_drops、event_sequence |
| 76 | u8 设备数、域数、事件数、保留 |
| 80 | 24 个 8 字节设备。u8 presence、flags，u16 code，u32 age_ms，未知年龄为 UINT32_MAX |
| 272 | 4 个 32 字节域。u32 ms、latched，u8 known、state、phase、owner，u32 inhibit、fault、warning，8 个 u8 gate |
| 400 | 4 个 16 字节环形事件。u32 ms，u8 slot、state、phase、kind，u32 inhibit、code |
| 464 | 仅 UDP。12 字节 UID，u16 描述长度，u16 分片偏移，512 字节描述，尾部补零 |

valid 位 0 至 5 依次表示 CPU、电压、温度、堆、CAN 丢帧累计和串口错误累计有效。设备 presence 为未知、未见、在线、离线、未配置。flags 位 0 至 6 分别为新鲜、有效、故障、驱动状态已知、驱动使能、新鲜度已知、有效性已知。在线与可用于闭环可分别判断。

域 known/state 位 0 至 5 依次为请求、许可、已授权、就绪、最终输出、驱动确认。known 清零代表该位未知。最终输出指软件输出通路，不保证实际电流或运动。gate 枚举从零开始为未知、通过、未通过、等待、旁路、不适用。reasons 按位号解释 inhibit，faults 字典按位号解释故障，缺失标签保留原始位号。

事件起始槽为 (event_sequence - event_count) mod 4。kind 1 至 7 为域状态、阻断、故障、警告、设备丢失、设备恢复、设备故障。一次上报同时变化时保留优先级最高的域事件，完整状态以当前快照为准。短时连续变化可能覆盖旧事件，不可用作无损日志。
