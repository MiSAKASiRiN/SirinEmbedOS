# FDCAN RouterLink

[SUPCAP-V3-METER 电流计](../Source/Devices/Supercapacitor/README.md#supcap-v3-meter-2) 可与板间链路共用物理总线。在需要读取的一端先声明 RouterLink，再按不同标准 ID 注册最多两个电流计对象。控制器仍由 RouterLink 管理，电流计独立接收，不参加会话或心跳。未注册的一端仍将该 ID 计入 `invalid_packets`。

当前 SDK 已实现独立逻辑 CAN、两端链路独占、按实际电机注册生成的启动映射、协议 v5 握手、Classic 电机帧双向转发、INS 融合姿态流、VT03/VT13 双向包桥、静态停止动作、消费者复位确认和固定映射自动重连。实现面向一台主控、一台 Router 和一条专用 FDCAN 链路；以太网 SirinRMT 桥接、微秒聚合期限和完整带宽准入仍是后续工作。本专题描述代码合同；编译和实机验证范围记录在[根变更记录](../CHANGELOG.md)与 [CAN 变更记录](../Source/IO/CAN/CHANGELOG.md)，单电机和特定故障试验不能外推到所有负载与恢复场景。

公共接入见 [CAN 模块](../Source/IO/CAN/README.md)、[RouterLink.h](../Include/SirinEmbedOS/IO/CAN/RouterLink.h) 和[电机模块](../Source/Devices/Motors/README.md)。父项目只使用公开接口；协议与转发实现位于 `Source/IO/CAN/RouterLink/`。

## 编译角色

父项目在 `add_subdirectory(SirinEmbedOS)` 前设置 `SIRINEMBEDOS_CAN_ROUTER_LINK_ROLE`。独立构建可在 CMake 配置时传入 `-DSIRINEMBEDOS_CAN_ROUTER_LINK_ROLE=MASTER`。角色取值区分大小写。

| 角色 | 启动声明示例（C++） | 资源 |
|---|---|---|
| `OFF`（默认） | 不声明 | 不保留链路控制器、远端 CAN 表、协议引擎、队列、桥接缓存或专用 UART 资源。保留本地 CAN、INS 和串口。 |
| `MASTER` | `SRNOS_CANRouterLinkConfig cfg{SRNOS_CAN_ROUTER_LINK_MASTER, 2, 1};` | 主控 CAN2 接路由板 CAN1，主控注册远程设备，可请求姿态和 VT03。 |
| `ROUTER` | `SRNOS_CANRouterLinkConfig cfg{SRNOS_CAN_ROUTER_LINK_ROUTER, 1, 0};` | 路由板 CAN1 连接主控，按配置导出本地总线、姿态和 VT03。 |

两端的声明示例均需在配置回调中调用 `SRNOS_CANRouterLinkConfigure(&cfg)` 并检查返回值。有效声明的角色与编译角色不一致时返回 `SRNOS_CAN_ROUTER_LINK_UNAVAILABLE`，不改变控制器所有权。启用角色但未声明时不启动链路，固件仍包含该角色的静态区。完全释放专用资源需选择 `OFF` 并重新编译。

角色通过 `SirinEmbedOS::Platform` 传播给应用。远端适配器回调仅在 `MASTER` 存在，远程 VT03 启动字段仅在启用 RouterLink 时存在。切换角色时，所有使用公共结构体的库和应用须按相同角色重编。协议保持 v5，CAN ID、帧格式及记录编码不变。

## 目标与当前范围

Router 运行基于 SDK 的固定固件，主控应用声明远程资源并持有电机对象。更换电机数量或组合时，主控注册生成新的启动映射，Router 固件无需为每种布局手写转发代码；Router 必须已经声明相容的下游硬件配置。运行中不能修改已冻结的资源、映射或总线模式。

| 能力 | 当前实现 |
|---|---|
| 链路与编号 | 两端独立选择原生 CAN1/2/3，编号可不同；`remote_canN` 始终对应 Router 物理 CAN N。CAN4 可作下游，不能作板间链路。 |
| 电机注册 | C610、C620、GM6020、DM、LK8016E 导出静态 RX/TX 与 STOP 描述，提供会话复位及反馈缺口 hook。 |
| 启动协商 | 业务、STOP、Stream 与 Packet 合计最多 64 条，分片传输、整表 CRC、冲突校验、提交冻结和激活。 |
| 电机业务 | `business_ready` 后转发已声明的 Classic 帧；Router 不运行电机控制对象，DJI 组帧按注册 slot 过链路独立处理，在 Router 重合成。 |
| 聚合与顺序 | 使用有界 FIFO 保存反馈，8 B 记录每包最多三条、短记录最多四条，同一实体至多一条。不会按载荷相同删除真实样本。 |
| 过载与断线 | 过期、旧样本、反馈缺口与队列溢出按有界策略软处理；会话故障清目标、停止下游，并以新 generation 重连同一冻结映射。 |
| INS 融合 | 主控启动请求一个固定姿态流，104 B 完整样本分成两帧；同型 Attitude getter、源序号/代理 epoch、时钟映射、原子发布与过期失效。 |
| VT03/VT13 | 首次注册表选择 Router 空闲 UART；双向完整包，主控复用 Input、VIDEO Message/VideoLink 和可选 sirinrmt.video。本地用法保持。 |
| 其他输入 | 以太网 SirinRMT 桥接尚未实现；VT 的 VIDEO 传输与以太网是不同通路。 |

仲裁 1 Mbit/s、数据 5 Mbit/s、BRS 是当前两板接入的工作配置；5 Mbit/s 不是业务净吞吐。250～500 Hz、两条总线各两个 DJI 和两个 DM 是待评估的负载场景，不能成为固定协议布局。反馈实际频率、控制发送频率和聚合率应分别统计；当前配置检查不等于完成最坏负载的带宽准入。

## 逻辑编号与资源所有权

`remote_canN` 对应公开常量 `SRNOS_CAN_CH_REMOTEN`，编码为 `0x81`～`0x84`；本地物理控制器仍为 1～4。控制器配置、HAL 与原始 FD API 只接受物理编号。

| Router 链路控制器 | 主控可映射的 Router CAN |
|---|---|
| CAN1 | remote_can2、remote_can3、remote_can4 |
| CAN2 | remote_can1、remote_can3、remote_can4 |
| CAN3 | remote_can1、remote_can2、remote_can4 |

例如主控 CAN2 接 Router CAN1：主控本地 CAN2 与 remote_can1 被链路占用，主控本地 CAN1 与 remote_can2 仍是不同资源。公开编号不压缩，也不因主控链路编号改变。

两端先在 `SRNOS_ApplicationConfigure()` 中调用 `SRNOS_CANRouterLinkConfigure()`，再注册远程电机；同时把本地链路控制器设为 FD+BRS。SDK 拒绝与已有 Classic adapter、raw 订阅、待发 one-shot 或 FD 订阅争用链路。声明成功后，公共 Classic/FD 入口不能旁路使用该物理控制器。

Router 仅公布已配置为 Classic 1 Mbit/s、无本地业务注册的空闲下游 CAN。所有对外公布的总线在 Prepare 时就归 Router 导出通路保留，包括握手等待窗口；父项目不能随后通过 one-shot 占用尚未完成映射的总线。最终映射只能使用这些资源，且不得使用链路控制器。已有本地用途和 CAN 配置不由握手重设。VT03 导出会在调度前预留候选 UART 和一份端点资源，仅首次完整映射选择其中一个端口并启动固定协议参数；该选择此后冻结。

普通远程 raw 订阅缺少实体、速率与完整静态描述，本轮不能据此生成映射，最终 Prepare 会拒绝。远程发送只能匹配已声明的 TX 记录；不支持任意未声明 CAN ID 的通用透传。主控同一通道上的本地资源用法保持独立。

## 从注册生成映射

`SRNOS_CANAdapterOps.describe` 在启动阶段只复制不可变元数据，不进行 I/O、不 poll 电机、不消费 pending 命令。每个 adapter 分配一个非零实体编号；一台电机的 RX、周期 TX 和事件 TX 可占多条记录。TX 描述周期为零时继承实际注册周期，进入线协议后必须是 1～1000 ms。

所有远程 adapter 还须提供 `transport_reset` 与 `on_rx_gap`；有 TX 的 adapter 必须通过纯读取的 `describe_stop` 提供完整 Classic 停止帧，RX-only 可以省略 STOP。STOP 与同一实体的 TX 使用相同 SID/flags，并至少匹配一种 TX 长度；DM Velocity 周期为 4 B，而管理事件和 STOP 为 8 B。DJI 分组 STOP 必须全零。64 条上限包含 STOP 和请求的 Stream/Packet：DJI 通常每电机三条，DM/LK 通常四条，共用组帧不省略各实体的 STOP 声明。

DJI 停止帧是对应组帧 ID 的 8 B 零指令，不等于驱动器失能；DM 是注册模式命令 SID 上的 `FF FF FF FF FF FF FF FD`，不能以全零 MIT 帧代替；LK 是 `0x140 + id` 上首字节 `0x80`、其余为零的关闭帧。Router 根据启动时冻结的载荷执行停止，不推测统一制动动作。

映射区分三类身份：

- 路由记录：Router 物理通道、方向、CAN ID、EXT、长度、匹配条件、group slot 和交付类别。
- 反馈实体：电机对象或固定 INS 输入流。DM 共享反馈 SID 时，以载荷偏移/掩码/值继续区分实体，不能只看 CAN ID。
- 源样本序号：每条记录的 16 位递增计数，用于检测相邻样本缺口；相同载荷可具有不同样本序号。

Router 检查 RX 匹配身份是否重叠、TX group slot 是否重复、原始 TX 与分组 TX 是否冲突、实体是否跨总线混用，以及下游实际配置与所有权。不能区分的声明拒绝启动。RX 导出位于物理接收后的订阅分发之前，主控按 remote 通道回注入既有 adapter；同一个物理样本不因多个订阅者重复过链路。

## 启动、提交和 READY

1. 内核启动前，两端声明链路和固定硬件用途，主控注册电机并按需声明远程 INS 和 VT03 UART。SDK 收集描述、检查容量、预留资源并冻结配置；配置回调不等待通信或创建线程。
2. 原生 CAN worker 运行后开始 HELLO/CAPABILITIES。能力响应回显主控 attempt ID，携带 boot ID / attempt generation，并声明 Router 链路控制器、可用下游位图与记录上限。
3. 主控通过 BEGIN 声明记录数与整表 CRC；MAP 每片传 1～3 条记录，收到对应 ACK 才推进。Router 暂存不完整表，重复同内容分片只重新确认。
4. COMMIT 检查记录数、CRC、字段与资源冲突。通过后一次冻结映射；未完整通过时不发布部分表，也不开放远程业务。
5. 主控先等待当前 generation 的全部本地消费者确认复位，再发送 ACTIVATE，避免 Router 首批输入早于主控接收门控。等待期间收包、超时与恢复继续，保留 3 s 事务期限。Router 进入传输 READY 并回复 READY_ACK；主控收到匹配 ACK 后再次清远程目标缓存，才开放 `business_ready`。重复 ACTIVATE 不重复安装表。

SDK 已运行、硬件控制器就绪、远程 READY、执行器已使能分别表示不同事实。`SRNOS_CANRouterLinkGetStatus()` 提供状态、失败原因、会话、映射摘要及收发/缺口/溢出计数；注册成功不等于允许立即发送。

业务门控覆盖 CAN Post、adapter poll、反馈回注入和最终硬件提交。`state == READY` 仅表示握手完成，应用须检查 `business_ready` 后才提交目标或使能。setter 保留对象 API 语义，未就绪时仍可能写入缓存，但 SDK 在初次 Prepare、故障关闭和重新开放业务前清空目标、pending、在线状态及反馈基线；旧目标和事件不会自动跨会话重放。

MASTER 在启动冻结前用 `SRNOS_CANRouterLinkSubscribe()` 登记最多八个独立消费者。各控制任务使用自己的句柄，在周期边界 `SRNOS_CANRouterLinkPollEvent()`；收到 `RESET_REQUIRED` 后先清 PID 积分、机构状态、目标和使能意图，再用同一 generation 调用 `SRNOS_CANRouterLinkAcknowledgeReset()`。一个任务不能替另一个确认，旧 generation 确认无效，未确认复位不能被后续 READY 覆盖。普通 TRANSPORT_READY / BUSINESS_READY 通知可合并，应结合状态查询。初次启动也要求确认，消费者不能等 READY 后才处理复位事件；无消费者时此条件自动满足。SDK 不在 CAN worker 调用应用控制回调，也不代替应用清控制器内部状态。

HELLO 周期为 20 ms，首次等待对端可无限持续。启动事务请求每 20 ms 重试；主控从采纳 CAPABILITIES 起、Router 从接受 BEGIN 起，各有 3 s 总期限，重发不会延长期限。READY 后每 50 ms 发心跳，250 ms 没有新的有效对端心跳则 FAULT，重复旧心跳不续命。

可恢复的握手/心跳超时、对端重启或故障、后端错误先关闭业务并清旧状态。至少等待 50 ms，确认板间硬件恢复且 TXBRP 无挂起请求后，才归还已取消帧的在途额度并以新 attempt ID / generation 重启握手。公开 reset generation 在故障时增加，协议 attempt generation 在 Restart 时增加，两者不可假定相等。boot ID、冻结映射和对端 generation 高水位保留，重连不重新注册或接受新表；旧 session 和可识别的旧启动/generation 包被隔离。

配置非法、对端控制器不符、映射非法或变化等错误保持关闭，不能通过重试绕过。修改电机布局需要重启进入新配置阶段。初次握手期间 native 恢复完成仍可释放已取消控制包额度，继续幂等事务，但不延长 3 s 期限。

## 协议 v5 的公共头与控制包

主控到 Router 使用标准 CAN ID `0x620`，反向为 `0x621`，全部 FD+BRS。接收允许 ESI，拒绝扩展 ID 和其他附加标志。所有多字节协议字段显式小端；原始 CAN payload 字节不改变，不复制 C/C++ 结构体 padding。

| 头偏移 | 字段 | 字节数 |
|---|---|---:|
| 0 | version，固定 5 | 1 |
| 1 | type | 1 |
| 2 | sequence | 2 |
| 4 | session / attempt ID | 8 |
| 12 | 消息包体 | 0～52 |

HELLO/CAPABILITIES 头携带发送者非零 64 位 attempt ID，包体另含 boot ID 和 generation；首次 attempt ID 等于 boot ID，恢复时使用新值。后续包使用混合双方 attempt ID 得到的非零 session。会话只隔离旧包，不提供身份认证。v5 不兼容 v1/v2/v3/v4，两端须同时升级。

编码选择能容纳内容的最小合法 FD 长度，尾部填零。控制包严格核对该长度和零填充。sequence 为 16 位，重试沿用请求序号，ACK 回显该序号；主控只接受当前阶段匹配的 ACK。

下表字段均相对包体起点；保留字段必须为零。

| type | 消息 | 包体 | FD 长度 |
|---:|---|---|---:|
| 1 | HELLO | role:u8, local_controller:u8, expected_router_controller:u8, available_bus_mask:u8, max_records:u16, reserved:u16, boot_id:u64, generation:u32 | 32 |
| 2 | CAPABILITIES | echoed_master_attempt:u64, router_controller:u8, available_bus_mask:u8, max_records:u16, reserved:u32, boot_id:u64, generation:u32 | 48 |
| 3 / 4 | BEGIN / BEGIN_ACK | record_count:u16, reserved:u16, hash:u32 | 20 |
| 5 | MAP | start_index:u16, count:u8, reserved:u8，随后 1～3 条记录 | 32 / 48 / 64 |
| 6 | MAP_ACK | end_index:u16, reserved:u16, hash:u32 | 20 |
| 7 / 8 | COMMIT / COMMIT_ACK | hash:u32 | 16 |
| 9 / 10 | ACTIVATE / READY_ACK | hash:u32 | 16 |
| 11 | HEARTBEAT | hash:u32, state:u8（READY=6）, reserved:3 字节 | 20 |
| 12 | ERROR | failure:u16 | 16 |
| 32 / 33 / 34 / 35 | DATA / EVENT / EVENT_ACK / EVENT_REJECT | 见业务及设备隔离章节 | 按实际内容 |
| 56 / 57 / 58 | DeviceState / DeviceAck / DeviceReset | entity:u8, phase:u8, reason:u8, reserved:u8, generation:u32 | 20 |
| 40 | TIME_REQUEST | master_t1_us:u32 | 16 |
| 41 | TIME_RESPONSE | echoed_t1:u32, router_t2:u32, router_t3:u32 | 24 |
| 42 | APPLIED_RECEIPT | tag:u8, stage:u8, source_sequence:u16, router_time_us:u32, payload:8 B | 32 |
| 48 / 49 | STREAM_FIRST / STREAM_SECOND | 固定 INS 记录的前 / 后 52 B；两片共享同一传输 token | 各 64 |
| 50 | PACKET | tag:u8, part:u8, total:u16, age_ms:u8, chunk:至多47 B | 按实际内容 |

role 为 MASTER=1、ROUTER=2。available_bus_mask 的 bit0～bit3 对应物理 CAN1～4，链路控制器位清除。Router HELLO 的 expected_router_controller 为零；主控填写预期 Router 链路控制器。MAP_ACK 的 end_index 是当前片末尾之后的记录索引。

业务、STOP、Stream 与 Packet 映射记录都固定 16 B；下表是业务记录：

| 偏移 | 字段 | 字节数 |
|---|---|---:|
| 0 / 1 | channel / entity | 各 1 |
| 2 | CAN id | 4 |
| 6 | period_ms | 2 |
| 8 / 9 / 10 | direction / flags / length | 各 1 |
| 11 / 12 / 13 | match_offset / match_mask / match_value | 各 1 |
| 14 / 15 | group_slot / delivery | 各 1 |

direction 是相对于主控 adapter 的 RX=1、TX=2；flags 仅允许 EXT，length 为 0～8。match_mask=0 时 offset/value 必须为零；非零 mask 仅用于 RX，offset 必须在 payload 内且 value 不能使用 mask 外的位。group_slot=0xff 表示原始帧，0～3 仅用于长度 8 的周期 TX 分组槽；delivery 为 PERIODIC=0、EVENT=1，当前 RX 仅支持 PERIODIC。

STOP 记录的 byte 0 为 `channel | 0x80`，byte 1 为 entity，byte 2～5 为 CAN ID，byte 6 为 flags，byte 7 为长度，byte 8～15 为完整停止 payload，不足 8 B 的尾部须为零。STOP、Stream 和 Packet 不能作为 DATA/EVENT tag；业务 tag 仍是完整 manifest（包含 STOP/Stream/Packet）的索引加一。

Stream 记录的 byte 0 固定 `0x40`，byte 1 为非零 entity，byte 2 为 kind（本轮仅 1：INS 融合），byte 3 保留为零，byte 4～5 为 `period_ms:u16`（1～10），byte 6～15 全零。内存记录的 channel=0，不参与物理 CAN 位图、下游恢复或 STOP；entity 不能与其他实体重合。一个 manifest 最多一个 Stream，仍占用 64 条总容量中的一条。Router 在完整映射校验时检查固定 INS 已启用；不可用以 MapInvalid 拒绝，HELLO/CAPABILITIES 不额外公布流目录。周期及输入选择随整表提交冻结，重连不能变更。

整表 hash 为 CRC-32/ISO-HDLC，初值与最终异或均为 `0xffffffff`：先输入 record_count 的两字节小端值，再按顺序输入所有 16 B 业务、STOP、Stream 与 Packet 记录。分片必须连续；片内容、count/hash 或重连映射与冻结表不符均保持故障关闭。只有整表校验成功后才发布映射，重复 COMMIT 不重复安装。

## 业务记录、聚合与时间

DATA（type 32）包体为一个字节 count，随后 1～4 条记录。每条记录为 `tag:u8 + source_sequence:u16 + age_ms:u8 + device_generation:u32 + payload[length]`；tag 是映射索引加一，长度从冻结映射取得。EVENT（33）使用相同布局，但 count 固定为 1，仅允许主控向 Router 发送事件类 TX 记录。EVENT_ACK（34）的包体为 `event_sequence:u16 + tag:u8 + reserved:u8`，总长度 16 B。

三条 8 字节 CAN 记录占用 `12 + 1 + 3 × (1 + 2 + 1 + 4 + 8) = 61 B`，向上取 DLC 64，末尾三个字节填零。公共边界、标签、截断和填充先校验；已知项的方向、内容、重复实体、代次、年龄或接纳失败逐项拒绝，不阻止同包其他合法项。格式合法不等于下游队列一定接纳。

反馈和周期 TX 使用一个 64 项 FIFO，保留顺序。打包器取当前可用样本，遇到同实体第二条、四条上限或容量不足即结束当前包；不等待所有设备到齐，也不把旧反馈覆盖为最新值。例如 `A1、B1、A2、C1` 分成 `A1+B1` 与 `A2+C1`。同样 CAN ID 的不同实体可以同时出现，前提是启动描述能够区分它们。

当前由现有原生 TX worker 事件唤醒并以毫秒兜底服务，具备机会式聚合，但没有为凑大帧增加 100～200 µs 的聚合定时器，不承诺微秒等待上限或跨板端到端截止。单电机、错相反馈和较疏到达都可能产生小帧；吞吐核算应使用实际包分布。

age_ms 表示发送端样本进入软件通路至打包时的整数毫秒年龄。接收端再加本地接收队列等待，使用本地 `SRNOS_TimeMs()` 减去该年龄回注入 adapter。该年龄不计打包后的硬件排队、仲裁和传输，不是完整跨板延迟；后述软件时钟估计只用于观测，不改变此 TTL 时间域。

样本软件年龄达到 20 ms 即过期；接收端按携带年龄与本地等待再次检查。原始帧进入 Router 下游软件队列时只得到剩余 TTL。已经交给硬件的帧不能靠软件年龄检查撤回，因此不将 20 ms 表述为线缆上的硬截止。

过期周期命令/反馈按样本丢弃；旧包、重复/倒序源样本不重复交付。RouterLink 16 包 RX 队列满时丢最旧包、保存新包并计 rx_overflow；Router 64 样本反馈 FIFO 满时同样丢最旧并计 sample_dropped。主控命令/事件队列满则 backend 拒绝接纳，保留原 adapter 提交语义；下游软件队列拒绝周期帧时计数丢弃，事件未接纳回复显式拒绝，不回复成功 ACK。这些情况本身不直接关闭 RouterLink。

源序号缺口增加 sample_gaps；反馈另增 feedback_gaps，先按 RX 身份向匹配 adapter 调用 `on_rx_gap`，再交付当前样本，不清控制目标或 pending。DM 从当前映射角重建连续角，DJI 将下一帧前值设为当前值；LK 多圈有效性须等新的 `0x92` 反馈。共享 DM SID 仍按 payload 区分对象；缺失期间转过的圈数无法恢复。

业务门控关闭后，主控仍按毫秒服务远程 adapter 的 `tick`，但不 poll、消费事件或提交普通业务；真正会话故障的 reset 已立即将反馈置为 offline，并清目标与 pending。

## INS 融合姿态流

主控通过 `SRNOS_INSConfigureRemote()` 声明请求，之后用 `SRNOS_INSGetAttitudeFrom(SRNOS_INS_SOURCE_ROUTER, &attitude)` 读取与本地相同的 `SRNOS_INSAttitude`。请求周期允许 1～10 ms，主控最大年龄允许 period～50 ms；建议起点为周期 2 ms、最大年龄 5 ms，不是自动默认启用。Router 固定固件须启用本地 INS。准备/预热期间可以握手并传无效状态，完整 RouterLink READY 不等于 INS VALID；主控仍须检查 `SRNOS_INS_VALID`。现有 GetAttitude、GetStatus、GetSnapshot 保持本地含义，用法及单位见 [INS](../Source/Services/INS/README.md)。

INS 服务持有 104 B 编解码；CAN RouterLink 只持有有界字节传输。所有整数显式小端，float 按 IEEE 754 binary32 原位编码，不进行向量量化或从 q 重算 Euler；C 结构体 padding 不上线。当前 flags 使用 16 位，不能编码高 16 位非零的未来标志；扩展此字段需升级合同。

| 完整记录偏移 | 字段 | 字节数 |
|---|---|---:|
| 0 / 4 | source sequence / source epoch | 各 4 |
| 8 | flags | 2 |
| 10 | bit0～1 source_mask，bit2～3 new_sample_mask，bit4～7=0 | 1 |
| 11 | phase | 1 |
| 12 / 20 | Router attitude_us / published_us | 各 8 |
| 28 / 36 | input_sequence[2] / input_age_us[2] | 各 8 |
| 44 | weights[2] | 8 |
| 52 | quaternion_wxyz[4] | 16 |
| 68 | euler_rad[3] | 12 |
| 80 / 92 | accel_m_s2[3] / gyro_rad_s[3] | 各 12 |

Type 48 传前 52 B，type 49 传后 52 B；每帧另有 12 B 公共头，均为 DLC64。头 sequence 是独立 16 位传输 token，两片必须同 token/session，与 32 位源融合 sequence 不同；本轮只有一个启动声明的固定流，因此包体没有额外 stream ID。源 sequence 不变也按周期传递，使有效性撤销能及时传播。

Router 到期捕获一次最新一致姿态和 phase，在两片投递期间保留该副本；没有按历史姿态追赶的 FIFO。TX 未完成对从捕获起达到 5 ms 则丢弃，下次捕获使用新 token。主控允许两片倒序到达，相同片重复同内容不重复应用，重复同 token 但内容改变则废弃该 token；新 token 替换未完成旧对，旧 token 不回退。首片进入 RouterLink RX 队列起达到 5 ms 的半包作废，单片在 RX 队列达到 5 ms 也丢弃。完整且同 session 才交付 INS 校验和原子发布；丢片、过期、非法载荷或暂时拥塞不单独触发整条 RouterLink 故障。

姿态保持 Router 已应用的安装变换、ROBOT 坐标系和相对 yaw；主控不再施加自己的板卡安装变换。主控用软件同步将两时间换算到自己的 TimeUs 域，代理 epoch 在新会话或源 epoch 改变时递增，源 sequence 保留。RemoteStatus 单独保留原始源时间、源 epoch、接收时刻、年龄和映射不确定度；时间不可映射、未同步或已过期时清 VALID，故障时立即撤销远端有效性并清半包，重连只使用冻结请求。原始 IMU、温控或完整 INSSnapshot 不在本轮传输范围。

`SRNOS_CANRouterLinkGetStreamStatus()` 是传输层诊断：tx_samples 表示两片已被硬件接口接纳，rx_samples 表示完整字节已交给 INS；均不等于姿态可用。它提供请求周期、active、token/session、帧数、完整样本数、丢弃、非法、半包超时和原始 104 B CRC。INS RemoteStatus.packet_crc 在换算时间/epoch 前计算，可按同一 session/token 的 RouterLink 记录对照；CRC 相同只能说明被比较载荷相同，不证明采样同步或每个中间状态都送达。

## 设备隔离、事件与物理总线恢复

设备反馈 online 由该 adapter 的反馈时效决定。缺少一台设备的反馈不改变其他设备、同一 CAN 组帧的其他 slot 或 VT/INS；CAN 电气 ACK 不能证明某台设备在线。主控组帧按 manifest group_slot 拆为独立实体项，Router 使用各项最新有效值重合成原生组帧。单项失效只清该 slot，原生队列最终准入再次过滤已隔离 slot，不能用整组全零 STOP 清除健康同组设备的目标。

合法周期命令在到达 Router 时刷新自身 `max(100 ms, 5 × period_ms)` 租约，与下游软件接纳分开；背压只计单项丢弃。真实租约到期只隔离该实体。事件每 5 ms 重试，受 100 ms 等待与原始样本 20 ms 期限约束。EVENT_ACK（34）仍表示软件接纳；EVENT_REJECT（35）包体为 `event_sequence:u16 + tag:u8 + reason:u8 + device_generation:u32`。Router 缓存最后事件的成功或拒绝终态，相同重试不再投递。已尝试事件超时结果未知，只隔离该实体；未尝试且队列中已过期的事件只计失败。

DeviceState（56）、DeviceAck（57）、DeviceReset（58）的包体均为 `entity:u8 + phase:u8 + reason:u8 + reserved:u8 + generation:u32`。Router 持有独立实体代次；状态 phase 0 表示关闭，1 表示可开放；Master Ack phase 0 表示应用已清理，1 确认恢复通知。Master 请求复位时携带当前已知代次，重复请求不会反复增加代次。所有消息校验 session，拒绝零代次、未知实体或旧代次。业务项也携带对应实体代次，旧在途 Data/Event 不能在同一 RouterLink 会话中恢复执行。

Master 只清匹配 adapter、事件和样本，发布 `DEVICE_RESET_REQUIRED`。每个消费者按 channel/entity 清对应应用控制状态，再调用 `SRNOS_CANRouterLinkAcknowledgeDeviceReset(consumer, event.entity, event.generation, event.session)`；未确认实体保持关闭。`SRNOS_CANRouterLinkGetDeviceStatus()` 返回命令 ID、group slot、原因、计数与输出门控，不能代替反馈 online。资源恢复及双方屏障完成后，SDK 在最终开放前再次清该 adapter，应用随后提交的新命令才有效。VT 消费者只确认设备事件，不清 Input，INS 不随设备代次失效。

设备 generation 的作用域是 RouterLink session。全链 RESET 立即作废旧设备等待事件；新会话首次 READY 按冻结表重建实体代次、准入和握手状态，不沿用旧会话的高代次或 blocked 标志。`reset_count/rejected_samples/event_failures` 按本机启动累计，不因重连归零。`GetDeviceStatus` 在当前会话实体未建立时返回 false；本地设备确认必须携带完整事件 session，且调用者已确认当前全链 RESET、当前实体仍有待确认位，不能用旧会话的同 generation 确认新复位。Router 硬件取消、probe token 和下游闭锁独立保留；若该总线仍隔离，新实体重新进入 BUS 复位并从 generation 1 增至 2。

原生物理总线不可用或持续有硬件请求且 20 ms 无发送完成时，隔离该总线所有映射实体：关普通准入、清软件队列、请求 abort，等待 TXBRP 真清；有界逐条探测冻结 STOP，仅本次新 TX slot 的 TXBTO 成功且 TXBRP 清才算完成。超时再次取消，50 ms 退避后尝试，不通过清软件计数伪造完成。不新增任务，不改变冻结时序。普通 native bus-off 恢复仍为原三次尝试与退避；失败不会拉低其他总线或板间 VT/INS。DeviceState 还需应用确认后才能开放目标。

板间控制器故障、心跳/握手超时、会话或协议错误仍按全链 RESET 处理并重连原表。全链重连不等待故障下游解锁，该总线自身输出 gate 保持关闭。原生已经上线的帧不可撤回；CAN4 没有本轮 native 等价的确认取消与 STOP 完成机制，已进入 SPI/MCP FIFO 的旧帧不能宣称已撤回，CAN4 实体一旦隔离保持关闭至重新启动，不自动声称其旧 FIFO 已清；相关硬件恢复仍是未验边界。

## 低速软件测时与 trace

主控每 100 ms 发四时间点软件测时请求，估算 Router 相对主控的低 32 位 TimeUs 偏移和 RTT。只接受 0～20 ms RTT，估算 uncertainty 为半 RTT 向上取整加 10 µs；超过 300 ms 无更新即失效。不调整系统时钟，不参与电机 TTL 或 RouterLink 业务门控。远程 INS 使用该偏移换算源时间，未同步时清姿态 VALID；软件不确定度仍不是硬件证明上界。

每条记录约每 16 个源序号取一份 Router 软件回执，回执队列 8 项；64 项 trace 环记录主控命令接纳、Router 下游软件接纳、Router 反馈观察、主控反馈交付、STOP 及延迟估计。各读者用独立游标调用 `SRNOS_CANRouterLinkReadTrace()`；慢读者从仍保留的最旧项继续，sequence 缺口表明观测覆盖。

命令延迟估计截至 Router 下游软件队列接纳，反馈延迟估计截至主控回注入；不包含电机执行保证。软件时间戳受排队、抢占、路径不对称和时钟漂移影响，uncertainty 不是经硬件证明的上界，估计可缺失或有小负值。TimeUs 比较跨度须小于 `2^31 µs`，不能直接相减未校准的两端计时。测时不是硬件时间戳、安全截止或身份认证，仍占低速链路带宽。

## VT03/VT13 双向包

公开配置与主控原用法见 [RemoteControl](../Source/Services/RemoteControl/README.md#经-router-使用-vt03vt13)。当前一个 VT03 Packet 端点占一条映射：byte0=`0x20`，byte1=非零entity，byte2=kind（1：VT03），byte3=Router物理串口枚举（1/2/4/5），byte4=flags（3：双向），byte5～15零。它不属于 CAN 物理通道、恢复位图或 STOP。首次 COMMIT 核对该串口处于预留候选位图，整表冻结后不能换端口；重新刷主控注册表但不重启 Router，不会绕过 MapChanged 拒绝。

PACKET 的头 sequence 为整包 token；part 从零递增，非末片固定47 B，末片取剩余字节。每片重复 tag/total/age，尾部使用最小合法 DLC 并填零；只在同 session、token、长度和连续片号全部吻合后发布完整包。接收上限309 B，发送及交付 FIFO 各4包；完整包年龄50 ms、未完成重组20 ms超时。缺片、冲突、重复、队列满或过期均计数，不能部分交付，也不会自动重传或借此引发全链路故障。故障/换会话清全部包队列和重组状态。

21 B遥控帧占一个48 B FD帧；39 B A5/0311占一个64 B FD帧，69 B A5/0311分为两片；309 B A5/0310分为六个64 B帧和一个48 B帧。还支持Router到主控的一字节0失效标记，它是桥内部记录，绝不写到物理UART。已有 A5/RC CRC仍完整检查；A5内嵌A9字节不转成遥控输入。

发送不等待凑满帧；Packet 每毫秒至多用一个分片额度，且只在控制/测时/回执、电机与INS本轮候选都未提交时使用剩余额度。未缩减原队列或改变优先级；高优先负载持续占满时 Packet 可能软过期，不能把该调度当成保证UART吞吐。采用同一保守1M/5M模型，RC每14ms、39 B 0311每25ms、0310每25ms的假设负载额外占线约6.33%；实际值应从`SRNOS_CANRouterLinkGetTraffic()`单端TX+RX的DLC差分核算，不能把假设频率当成实测。

`SRNOS_CANRouterLinkGetPacketStatus()` 独立于原RouterLink/INS状态ABI，区分完整包与分片、满队列、过期、错误、重组超时、重复/错序和复位清理。其rx_packets表示入服务FIFO，不代表服务解析成功；tx_packets表示所有分片已被CAN硬件接纳，不代表Router UART完成。READY、UART hardware_ready、Input online是三个独立事实。

## 调度与资源预算

链路状态机复用被保留控制器的原生 TX worker，不增加线程。RX worker 只复制到 16 项 FD 接收队列并唤醒 TX owner；原生完成事件归还最多两个硬件在途额度。协议 owner 使用 `Tick(now_ms)` 独立推进超时，即使 TX 在途已满也不能停止故障检查。ISR、普通 RX 回调和其他 worker 不并发修改握手状态。

每次服务最多向硬件提交两个帧：控制包优先，然后测时/抽样回执；普通业务在一对 Stream 与一包 Classic 聚合之间轮转。有未完成对时优先续第二片，完成对后若 Classic 有积压，下一对前给它一次机会；控制/测时仍可插入。周期到期只采最新状态，不累积错过的周期。故障 STOP 在普通调度之前提交，最终白名单不会放行 Stream。持续负载仍须核对 CPU、线程栈、队列和实际发送速率，轮转不提供线缆或应用的硬截止保证。

| 资源 | 当前边界 |
|---|---|
| 启动记录 | 64 条业务、STOP、Stream 与 Packet 合计，Engine 自含静态存储 |
| FD 控制/业务接收 | 16 项 |
| 反馈与周期命令 FIFO | 64 项 |
| 事件 FIFO | 仅 MASTER，8 项，另有一个当前待确认事件 |
| 链路硬件在途 | 最多 2 帧 |
| Stream 传输副本 | ROUTER 保存 104 B 发送副本，MASTER 保存 104 B 重组槽，无历史 FIFO |
| 消费者 / trace / 测量回执 | 8 / 64 / 8（测量回执队列仅 ROUTER）；VT03 桥在每端占一项消费者，与应用共用上限 |
| 远程 Classic context | 仅 MASTER，最多三个普通 BSS 存储槽；默认每槽 16 adapter、32 route、16 one-shot、4 group |
| 普通 FD 软件 TX 存储 | 其他普通 FD 通道仍按原合同分配；专用 RouterLink 不再分配该路 64-slot FD heap 队列 |

Cortex-M7 ABI 下 Record 内存对象为 20 B、线格式 16 B，FDFrame 为 72 B。Stream 在既有 RouterLink 状态外增加两份 104 B 字节副本、绑定/状态/调度字段与独立流量统计；没有新增线程、heap、DMA 缓冲或链接段。默认三个 remote context 为 9936 B、四个本地 context 为 52224 B；Packet 额外使用四条 TX、四条 RX 队列和一份重组存储，固定包存储及状态共 2998 B；VT03 服务和 deferred Serial 另计。RouterLink 与桥接服务的最终静态大小以实际 map 核算。Engine、runtime 和 remote context 使用静态普通 BSS，本地 Classic context 保持 ITCM 启动显式清零。最终以同一固件 map、启动 heap 预算与栈水位核算，不能将 heap 预留、预算余量或静态段空隙当作运行期空闲。remote 的 adapter/route/one-shot/group 容量宏分别为 `SRNOS_CAN_REMOTE_MAX_ADAPTERS`、`SRNOS_CAN_REMOTE_ROUTE_CAPACITY`、`SRNOS_CAN_REMOTE_ONESHOT_Q_LEN`、`SRNOS_CAN_REMOTE_GROUP_SHADOWS`；前三项 1～64，group 1～24。它们是静态上限，不按实际电机数动态分配。

## DLC 流量统计与带宽核算

`SRNOS_CANRouterLinkGetTraffic()` 在任务上下文复制独立 `SRNOS_CANRouterLinkTraffic`，按 raw DLC 0～15 返回累计 TX/RX 帧数。TX 在硬件接口接纳时累计，RX 在接收 worker 观察到 RouterLink 地址帧时累计，包含握手、测时、Classic 与 Stream，也包含随后被协议拒绝的晚到/非法包。它不计硬件自动重发、错误帧或线上仲裁失败；用有界窗口的 uint32 无符号差值核算，并对照双方交付与错误统计，不能当作示波器测得的占用。

以标准 11 位 ID 的 ISO CAN FD+BRS 为例，D 是向上取合法 DLC 后的 payload 字节数。标准头 22 bit，CRC17/21 字段分别为 28/33 bit（包含固定填充及 delimiter），ACK/EOF 共 9 bit，帧间隔 3 bit；动态填充应用于头和数据。字段依据 [Linux CAN 长度定义](https://raw.githubusercontent.com/torvalds/linux/master/include/linux/can/length.h)，CRC 分界及 DLC 见 [Infineon AN220278](https://documentation.infineon.com/traveo/docs/yar1680597282748)。

下面取分段动态填充上界，并把速率切换的 BRS 与 CRC delimiter 整 bit 都按较慢仲裁速率计，得到保守估算；Rn、Rd 分别为仲裁/数据 bit/s，C(D)=27（D≤16）或 32（D>16）：

```text
T(D) ≤ (30 + ceil(17/4)) / Rn
     + (8D + 5 + C(D) + ceil((8D+5)/4)) / Rd
```

该值包含帧间隔，忽略错误重传；分段舍入可能多计填充，因此不是精确线长。1 Mbit/s / 5 Mbit/s 下：

| DLC 字节数 D | 单帧保守时间 |
|---:|---:|
| 16 | 73.8 µs |
| 20 | 82.8 µs |
| 24 | 90.8 µs |
| 32 | 106.8 µs |
| 48 | 138.8 µs |
| 64 | 170.8 µs |

计算示例假定一台电机：500 Hz 命令和 1 kHz 反馈均独立成 29 B 业务包、补齐 DLC32；双向心跳总 40 帧/s（DLC20），每秒 10 次测时请求/响应（DLC16/24），命令/反馈每 16 个样本产生一次回执（合计约 93.75 帧/s，DLC32）。这组假设的电机与控制流量保守占线约 17.52%，不含启动、额外事件或错误重传：

| INS 请求 | INS FD 帧率 | INS 增量 | 示例总占线 |
|---|---:|---:|---:|
| 不请求 | 0 | 0 | 17.52% |
| 500 Hz（2 ms） | 1000 帧/s | 17.08% | 34.60% |
| 1000 Hz（1 ms） | 2000 帧/s | 34.16% | 51.68% |

这些是指定帧率下的解析估算，不是本次板测结果或自动准入判据。实际源反馈率、聚合包分布、发送成功率及两个方向的共享仲裁应从统计窗口取得；多电机应按真实组合重新计算，不能把一台电机的占比直接当全系统上限。500 Hz 是为后续电机/输入和突发保留空间的起点，1 kHz 仍需实测 CPU、队列、姿态年龄和故障恢复。

## 后续输入与实时性工作

| 后续能力 | 接入方向与必须保留的语义 |
|---|---|
| Ethernet SirinRMT | 转发 SDK 已识别的 SirinRMT 载荷及来源/时间，复用解码；不搬运整个 Ethernet/IP/UDP 帧。 |
| 其他 Message 传输桥接 | VT03 VIDEO 已接入；其他 transport 仍需明确方向、防回环和有界分片，大消息不能占满电机实时缓冲。 |
| 微秒聚合与测时验收 | 不能抢占已用 TIM2、TIM7/SysTick 或忙等凑帧；现有低速软件测时须与外部依据比较，不等于微秒截止保证。 |
| 带宽准入 | 按反馈上限、最坏聚合率、双向仲裁、重试、测时与下游负载计算；软丢弃和重建基线不等于保留漏失的圈数。 |
| 设备业务接纳 | setter 保留对象语义，未就绪期间缓存会在业务开放前清除；如需方法级拒绝，须另行定义 API。 |

这些项目尚未由当前 CAN manifest 或线格式自动提供。Input 来源注册仍在启动时冻结，握手不能在运行期追加来源；现有 [Input](../Source/Services/Input/README.md) 与 [INS](../Source/Services/INS/README.md) 的本地合同继续有效。

## 验证方法与剩余验收

测试套件和专用 BringUp 固件保留在本地忽略目录，不进入 SDK 分发。当前实现需按层验收，完成情况写入 CHANGELOG：

- 主机：Stream 两片原子/倒序/重复/改变内容/超时/时钟与 token 回绕、READY 与消费者门控、混合调度、断链恢复及旧 session 隔离；STOP/64 条容量、固定映射重连、generation 隔离、八消费者独立确认、断链期间写目标后清零、DM 四模式和共享 SID、软丢弃与反馈基线重建、重复事件、心跳/指令租约、TX 堵塞时超时仍推进。
- 编译与内存：SDK Minimal 与实际两个父工程使用同一 SDK；公共头 C11/C++17、命名与依赖闭包；核对 map、heap、队列和线程栈。
- 首个电机闭环：Router CAN2 的 GM6020 ID3，以零输出验证主控 remote_can2 注册、自动映射、READY、反馈回注入及状态计数；输出目标和运动测试单独明确。
- 负载与故障：逐步增加两路电机、突发反馈和 CAN4，检查停止白名单、单端重启、消费者不确认、板间及下游 bus-off、取消完成后额度归还、ACK 丢失；记录年龄、缺口、队列、CPU 与总线错误。软件延迟估计需与外部测量比较。

DM/LK、CAN4 转发、物理断线/bus-off 和混合电机负载仍需相应硬件验收；单电机、调试暂停恢复或独立物理 FD 速率测试不能替代这些验证。
