# 图传自定义数据与遥测

本地串口可在所有编译角色下使用。RouterLink 远程发送入口仅在 MASTER 构建中可用，ROUTER 经专用桥接端点处理转发。

使用远程 VT 端口时，VideoLink 经 FDCAN 发送完整 0x0310 帧。发送成功表示复制入本地队列，接收消息保留源样本年龄。 [主控接入](../../../Docs/FDCANRouter.md)

公共接口为 `SirinEmbedOS/Services/VideoLink.h`。服务复用 [Telemetry](../Telemetry/README.md) 的注册表和最新值缓存，以 A5 `0x0310` 发送固定 300 字节，以 `0x0311` 接收 30 或 60 字节。VT03 与 A5 共用一个 Serial RX 所有者；不创建新任务，不操作电机，不把自定义数据映射为遥控输入。

图传两端固件及主机客户端必须支持这里的 `0310/300 B` 格式。UART TX 完成、图传监视计数增加或其他自定义命令能回传，都不能代替完整 `0310` 应答匹配；`0309/30 B` 与旧 `0310/150 B` 不自动转换为本服务的 300 B 合同。SDK 不截断遥测或静默切换上行格式。

## 接收自定义下行

RM2027 的 0311 载荷为 60 B，RM2026 为 30 B，发送端上限 75 Hz。旧常量 `SRNOS_VIDEO_LINK_DOWNLINK_BYTES` 仍为 30，通用接收缓冲按 `SRNOS_VIDEO_LINK_DOWNLINK_MAX_BYTES`（60）分配。SM、SRMT、SRVL 前缀保留，原生 SRMT 和 SRVL v1 请求只接受 30 B。其它数据可以在应用配置阶段或 bind_channels 中注册一个接收函数。以下 C11 片段展示仅接收自定格式的入口。

```c
#include <SirinEmbedOS/Services/VideoLink.h>
static bool receive_custom(const uint8_t *data, uint16_t len, uint8_t seq,
                           uint32_t received_ms, void *user) {
    (void)seq; (void)received_ms; (void)user;
    if (len != 60 || data[0] != 0x42) return false;
    /* 在这里把需要的字段复制到应用自己的有界队列。 */
    return true;
}
static bool register_custom(void) {
    return SRNOS_VideoLinkRegisterReceiver(receive_custom, NULL) == SRNOS_VIDEO_LINK_OK;
}
```

回调在 InputIO 内执行，数据仅在调用期间有效。禁止等待、分配、外设收发或递归分发。返回 false 或未注册均计入丢弃。收到的自定义帧不会自动改变遥控器状态。达到上行上限时没有 ACK 和目录的额外额度，正常业务应留出余量。

## 启用与注册

只读取摇杆、档位和键鼠时，可按 [VT03/VT13 接收示例](../RemoteControl/README.md#vt03vt13-接入) 配置 RX。下面的设置用于在同一链路上收发业务数据。

在 `SRNOS_ApplicationConfigure` 中配置 VT03 通道为 921600/8N1、RX/TX 全双工，设置 `config->remote.vt03_port` 和 `config->remote.video_link_enabled=true`。默认关闭。在线路上连接 MCU TX → 接收机 RX、接收机 TX → MCU RX 及共地。

VT03 的基础串口格式与 VideoLink 的 RX/TX 全双工要求分别由模块纯校验函数维护，系统预检和实际绑定复用这些规则；不额外创建串口所有者或发送线程。

通过 FDCAN Router 使用远端 VT03/VT13 时，RemoteControl 在启动期准备远程发送端点，主控仍使用本页的 `RegisterTelemetry`、`Send`、`GetStats` 和 Message VIDEO 接口。一个 VideoLink 实例只能选择本地或远程端点，注册同样冻结；具体资源声明见 [RemoteControl](../RemoteControl/README.md)。主控将完整 309 B A5/0310 帧复制给有界桥队列，Router 收齐后提交 UART；上行共享 50 Hz 限速，反向转发 39 或 69 B 的完整 0311 帧。发送统计记录本端提交结果，不能据此认定远端 UART 已发送或图传对端已收到。

在 `SRNOS_ApplicationConfigure`（或静态初始化）中注册 Telemetry 字段，早于 SirinLink 准备时冻结目录。在稍后的 `config->bind_channels` 回调中绑定图传路由，此时 Serial/RemoteControl 已准备好，VideoLink 路由尚未冻结：

```c
#include <SirinEmbedOS/Services/VideoLink.h>
static SRNOS_TelemetryHandle angle;

static bool register_telemetry(void) {
    const SRNOS_TelemetryDescriptor d = {
        "motor.angle", "deg", SRNOS_TELEMETRY_FLOAT32, 10
    };
    return SRNOS_TelemetryRegister(&d, &angle) == SRNOS_TELEMETRY_OK;
}

static bool bind_telemetry(void *user) {
    (void)user;
    return SRNOS_VideoLinkRegisterTelemetry(angle, 1, 100, 500) == SRNOS_VIDEO_LINK_OK;
}
```

业务任务读取自己的设备快照后调用 `SRNOS_TelemetryPublish(angle, value, sampled_us, valid)`，`sampled_us` 使用 `SRNOS_TimeUs()` 时间域。服务按注册周期自动发送最新值。注册不会自动读取设备：电机类型、角度含义和有效性仍由父项目定义。

每个路由需要唯一 handle 和非零 wire ID，最多 32 项；周期 20..60000 ms 且为 20 或 25 的倍数，新鲜度上限 20..60000 ms。名称、单位、类型来自已有 Telemetry 描述。注册在调度器启动前冻结，不支持运行期解绑。Telemetry 的 `max_hz` 是 SirinLink 订阅上限，图传周期独立设置；例如温度描述 `max_hz=5`，图传周期 1000 ms。

## 调度、接收与资源

- 同周期值聚合，每包最多 17 项。全通道最多 50 包/s（最小间隔 20 ms），包含样本、描述、ACK 和手动 Send；共享限速不允许多任务绕过。
- 优先发送到期样本，其次 ACK，最后描述。描述每 5 s 重播一轮，也可主动请求。高负载下 ACK/目录可能延后；注册总负载应留出余量。
- 发送非阻塞，Serial 忙时保留到期状态；恢复后发送最新值并跳过错过周期，不补发历史积压。无线链路不保证送达，无自动可靠重传。
- 离线、未发布、未来时间戳或样本超龄以 `valid=0` 发送；接收端也必须检查本地接收时效。
- 带 SM 或 SRMT 前缀的 `0311` 交给 [Message](../Message/README.md)：SRMT 是 SirinRMT 原生载荷，SM 的 10 B 头部后最多携带 20 或 50 B 通用消息，各业务订阅自己的 service/type。无路由/拒绝时累加 rx_dropped；rx_messages 统计收到的0311。保留 SRVL 请求由服务处理，不刷新物理遥控在线状态。
- `SRNOS_VideoLinkSend` 复制调用方恰好 300 字节；返回 OK 仅表示进入本地 Serial 队列或远程桥的本端队列。`GetStats` 提供计数，所有运行期 API 仅限任务上下文。
- 使用 InputIO 的3072 B栈和优先级47。VideoLink 保留固定遥测路由和包缓冲，接收存储由 Message 的启动期队列统一管理。A5发送临时栈帧309 B；注册满额、长期空口拥塞和不同接线应分别验证。

远程会话失效时，InputIO 清除未完成的 SRVL ACK、目录进度和发送工作区；应用的 Telemetry 描述和值仍保留。后续发送重新读取当前值及其原始采样时间，不重放旧 ACK。收到的远程 0311 使用桥归一化到主控时钟域的接收时间进入 Message/SirinRMT，使运输年龄继续参与业务 TTL；诊断 `last_rx_ms` 则记录本机处理完整帧的时刻。CAN worker 不直接执行 Message handler。

## SRVL v1 载荷

所有整数和 float32 位模式均小端，保留位和尾部填零。A5 外层使用标准 CRC8/CRC16；`0310` 数据恰好 300 字节。

| 偏移 | 大小 | 内容 |
|---|---:|---|
| 0 | 4 | ASCII `SRVL` |
| 4 | 1 | 版本 1 |
| 5 | 1 | 类型：1 样本、2 描述、3 ACK |
| 6 | 1 | 项数：样本 1..17、描述 1、ACK 0 |
| 7 | 1 | 保留 0 |
| 8 | 4 | 发送包序号，uint32 回绕 |
| 12 | 4 | MCU 观测时钟毫秒低 32 位 |

样本从偏移 16 开始，每项 16 字节：`id:u16, type:u8, valid:u8, sampled_ms:u32, publication_sequence:u32, value_bits:u32`。类型沿用 Telemetry：1=float32、2=int32、3=uint32、4=bool。传输序号与发布序号不同；一次发布可多次传输。

描述从偏移 16 开始：`id:u16, type:u8, name_length:u8, unit_length:u8, reserved:u8, period_ms:u16, max_age_ms:u32`；偏移 28 后紧跟名称和单位 UTF-8 字节，不附 NUL。名称 1..63 字节、单位 0..15 字节。接收端按 ID 合并描述与样本。

`0311` 保留请求为 30 字节：`SRVL`、版本 1、操作码（`0x80` 请求目录，`0x81` Ping）、两个零字节、`request_id:u32`、18 字节调用方内容。ACK 偏移 16..45 原样回传完整 30 字节，供端到端匹配；操作 `0x80` 同时重新安排目录。带 SRMT 或 SM 前缀的载荷按各自格式解码，并按 service/type 分发至已注册的 Message 路由。消费方式由该路由选择 FIFO、LATEST 或回调；格式无效、无匹配路由或分发失败会计入丢弃。

无认证、加密或可靠事务语义；有副作用的业务命令需父项目另行定义权限、时效和幂等性。当前服务只提供数据通路。

变更与验证边界见 [CHANGELOG](CHANGELOG.md)。
