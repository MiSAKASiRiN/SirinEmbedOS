# CAN 通路

Debug 下，[达妙单次调试](../../Devices/Motors/README.md#达妙单次调试)可在一次调用期间观察指定本地 Classic 通道的全部反馈 SID。全系统同时只允许一个调试调用。内部接收回调在短临界区中匹配和复制帧，退出调用前同步解除观察，不修改冻结路由表、硬件过滤器或普通分发计数。`rx_no_subscriber` 仍只反映常规订阅的匹配结果。未调用时仅保留一个空指针和接收路径的空值检查；非 Debug 构建移除该路径。

Native/External 管理硬件收发，Router 管理 Classic 路由与 adapter，FD 管理独立的 FD 原始订阅与 one-shot 队列，RouterLink 管理专用板间 FD 的启动映射、握手和远程业务；三个 FDCAN handle、MCP 的 SPI/CS/INT 绑定与 GPIO EXTI 接线在 Board/Support/IO/can_board.cpp。硬件配置类型独立于 router context，MCP SPI 默认绑定共享同一配置。固定表之外无默认设备，显式 Attach 合同保持。

## 逻辑通道与板间链路声明

父工程在加入 SDK 前设置 `SIRINEMBEDOS_CAN_ROUTER_LINK_ROLE`。默认 `OFF` 仅保留本地功能，`MASTER` 支持远程逻辑通道，`ROUTER` 支持向主控导出本地资源。详见 [RouterLink 编译角色](../../../Docs/FDCANRouter.md#编译角色)。

物理控制器配置仍是 `SystemConfig.can[0..3]` 对应本地 CAN1～4。`Channel.h` 的逻辑通道将本地和远端分开：原本地通道值 1～4 保持；`SRNOS_CAN_CH_REMOTE1`～`SRNOS_CAN_CH_REMOTE4` 编码为 `0x81`～`0x84`，分别表示 Router 的物理 CAN1～4。`Controller.h`、FD 原始 API 和 HAL backend 只接受物理编号，不用 remote 值索引硬件数组。

`RouterLink.h` 提供一次性的 `SRNOS_CANRouterLinkConfigure()` 启动声明，默认不声明即禁用。MASTER 与 ROUTER 各自选择本地 CAN1/2/3；CAN4 不作为链路，但可注册本地 CAN4 或 `remote_can4` 上的设备。MASTER 另外填写预期 Router 链路控制器号，ROUTER 的 `router_controller` 填 0。编号可以不同；Router 的链路控制器对应 remote 通道被保留，其余 remote 编号不递补。

[SUPCAP-V3-METER](../../Devices/Supercapacitor/README.md#supcap-v3-meter-2) 可在链路声明后通过专用设备接口绑定至多两个本地只读对象。每个对象独占一个标准 ID，禁止使用 0x620 和 0x621。两端分别按需注册。有效电流计帧在 RX 任务内分流，不进入链路队列、心跳、错误计数或链路 DLC 统计。公共 raw 订阅和发送仍受限，统计总线占用时需另计电流计流量。

配置回调先声明链路，再注册提供静态路由描述的远程电机 adapter。本轮远程 raw Classic 订阅缺少实体与完整描述，最终 Prepare 会拒绝；普通本地 raw 用法不变。同一声明重复调用成功，角色与构建不符返回 `SRNOS_CAN_ROUTER_LINK_UNAVAILABLE`，同角色更换控制器返回 `SRNOS_CAN_ROUTER_LINK_CONFLICT`；冻结后返回 `SRNOS_CAN_ROUTER_LINK_FROZEN`。首次声明若选中已有 Classic adapter、raw 订阅、待发 one-shot 或 FD 订阅的控制器，也返回 CONFLICT 且不改变所有权；可以在配置阶段解除原占用后重试。声明成功后公共 Classic/FD 注册与发送入口返回各自的 `RESERVED` 错误，禁止业务旁路使用链路。

链路控制器还必须在 `SystemConfig.can[]` 中设为合法 FD+BRS；`SRNOS_SystemValidate()` 和最终 CAN Prepare 都核对该要求。未声明链路的本地 Classic/FD 用法、容量和工作线程保持原合同。未声明 MASTER 或在 ROUTER 上注册 remote 返回 `SRNOS_CAN_UNAVAILABLE`。

以下为可并入父项目配置回调的 C++17 片段，展示主控 CAN2 接 Router CAN1；Router 端应声明 `{SRNOS_CAN_ROUTER_LINK_ROUTER, 1, 0}` 并将本地 CAN1 配为 FD+BRS：

```cpp
#include "SirinEmbedOS/Kernel/Startup.h"
#include "SirinEmbedOS/Core/C/Fault.h"
#include "SirinEmbedOS/IO/CAN/RouterLink.h"
#include "SirinEmbedOS/Devices/Motors/DM/DM.hpp"

static SRNOS::Devices::DMMotor motor;
extern "C" void SRNOS_ApplicationConfigure(SRNOS_SystemConfig *config) {
    config->can[1] = {SRNOS_CAN_MODE_FD, 1000000, 5000000, true};
    const SRNOS_CANRouterLinkConfig link{SRNOS_CAN_ROUTER_LINK_MASTER, 2, 1};
    SRNOS_ASSERT(SRNOS_CANRouterLinkConfigure(&link) == SRNOS_CAN_ROUTER_LINK_OK);
    const SRNOS::Devices::DMConfig dm{
        SRNOS::Devices::DMModel::DM4310, 1, 0,
        SRNOS::Devices::DMMode::MIT, {12.5f, 30.0f, 10.0f}
    }; // 型号、模式、量程和反馈 SID 须与实物一致。
    SRNOS_ASSERT(motor.registerCan(SRNOS_CAN_CH_REMOTE2, dm, 2) == 0);
}
```

这里的 `remote_can2` 是 Router CAN2；主控本地 CAN2 和 `remote_can1` 均被链路占用。`SRNOS_CANChannelGetInfo()` 返回位置、物理号和注册所有权，不表示硬件健康或链路 READY。`SRNOS_CANRouterLinkGetConfig()` 只在冻结后返回副本。两个接口均无分配，仅用于配置/任务上下文查询。

协议 v5 已接入启动 manifest、握手、业务门控、Classic 电机帧双向转发和固定 INS 融合姿态流。C610/C620/GM6020/DM/LK8016E 根据实际注册导出 RX/TX 身份、group slot、周期和静态 STOP；业务、STOP 与 Stream 合计最多 64 条，通常 DJI 每台三条、DM/LK 每台四条；请求远程 INS 另占一条。远程 adapter 必须有复位/缺口 hook，有 TX 时还须有有效停止帧，RX-only 可省略 STOP。Router 只导出空闲且配置为 Classic 1 Mbit/s 的下游，全部广告总线从 Prepare 起保留。映射拒绝 RX 重叠、TX slot 重叠、实体跨总线和容量冲突；原始发送须匹配已声明记录。Router 不创建电机对象，两端须同时使用 v5，不接纳 v1～v4 帧。

`SRNOS_CANRouterLinkGetStatus()` 在 SDK Prepare 后返回任务上下文副本，包含状态、失败原因、会话、映射 hash/记录数、业务门控、generation、重连/复位/停止计数、消费者待确认数及样本/队列/测时统计。传输依次经过 DISCOVER、BEGIN/MAPPING、COMMIT、ACTIVATE 和 READY；角色路径可略过部分状态。应用须检查 `business_ready` 后才提交目标或使能，传输 READY、软件接纳、物理发送和执行器执行是不同事实。

MASTER 可在启动时用 `SRNOS_CANRouterLinkSubscribe()` 登记最多八个独立消费者。各任务在控制周期边界用自己的句柄 PollEvent，收到 RESET_REQUIRED 后先清 PID/状态机/目标/使能意图，再 AcknowledgeReset 当前 generation；旧代确认无效，未确认复位不被后续 READY 覆盖。初次启动也需要确认，无消费者则自动满足。普通就绪通知可合并，应用同时查询状态；SDK 不在 CAN worker 调用父项目控制回调。

设备输出隔离使用当前 RouterLink session 内的独立代次，不改变全链 generation。消费者收到 `SRNOS_CAN_ROUTER_LINK_EVENT_DEVICE_RESET_REQUIRED` 时，依据 `event.channel/entity` 只清对应设备的控制状态，再调用 `SRNOS_CANRouterLinkAcknowledgeDeviceReset(consumer, entity, generation, event.session)`；其他设备、VT 和 INS 状态不清。`SRNOS_CANRouterLinkGetDeviceStatus(entity, &status)` 可查物理 channel、命令 ID/group slot、输出状态、原因和计数，该状态不是设备反馈 online。未确认实体保持关闭；全部消费者确认且物理资源恢复后，双方完成代次屏障，在最终开放前再次清该 adapter 缓存。应用只可在该实体 READY 后重新提交目标。VT 内置消费者对设备事件只确认，不使 Input 失效。

设备代次仅在同一 session 内比较；任一侧重启或链路新会话建立时，从已冻结 manifest 重建实体状态，代次从 1 开始。全链 RESET 取代旧设备事件，消费者先确认全链复位；设备确认同时校验事件的 session、设备代次和该消费者的 pending 位，迟到的旧会话确认不能释放新会话同代次的设备。`GetDeviceStatus` 在新会话设备状态尚未建立时返回 false；reset/reject/eventfail 计数按本机启动累计。Router 的原生取消、STOP 探测及 CAN4 闭锁不随会话重建清除，仍隔离的物理总线会在新实体状态上重新施加 BUS 门控。

主控先等待全部消费者确认当前 reset generation，才发送 ACTIVATE；收到 READY_ACK 后最后再次清远程对象缓存，再开放 `business_ready`。这使 Router 不会在主控仍清理本地状态时开始发送首批输入；初次启动和自动重连使用同一屏障。等待 ACK 期间 RX、Engine Tick、STOP、原生恢复与事务期限继续推进，worker 保留 1 ms 有界等待，不使用固定启动延时。Router 的全局转发不等待应用消费者；VT 等服务仍须完成自己的复位清理与外设就绪才生产或消费数据，不能独立延迟 Router business 而先发 READY_ACK。

门控关闭时 one-shot 返回 `SRNOS_CAN_NOT_READY`，adapter 不 poll，反馈回注入和最终硬件提交也关闭。setter 保留对象语义，但未就绪期间写入的目标/pending 在开放前清除，应用须在开放后重新提交。初始 HELLO 每 20 ms 可无限等候，事务总期限 3 s（包含等待消费者 ACK）、重试 20 ms；READY 心跳每 50 ms，250 ms 无新有效心跳则故障。可恢复故障关闭业务、清目标并至少等待 50 ms，以新 attempt/generation 重连同一冻结映射；配置、身份、映射不兼容保持关闭。运行中不能换表或自动重放旧命令。

远程融合通过公开 [INS API](../../Services/INS/README.md) 声明：主控先配置 MASTER RouterLink，再调用 `SRNOS_INSConfigureRemote()`，周期 1～10 ms、最大年龄 period～50 ms；建议起点为 2 ms / 5 ms。启动 manifest 追加一个 channel=0 的 Stream，entity 与电机实体不重复；该编号不对应物理 CAN，不改变 `remote_canN`。Router 固定固件启用本地 INS 才能接受此请求，服务预热或临时无有效姿态不阻止电机握手。

主控使用 `SRNOS_INSGetAttitudeFrom(SRNOS_INS_SOURCE_ROUTER, &attitude)` 获取与本地相同的 Attitude 类型，仍检查 VALID；原 GetAttitude/Snapshot/Status 保持本地含义。Router 的安装变换已应用，不再套用主控本地安装变换。原始 source sequence 保留，epoch 在主控代理中随会话/源融合复位改变；两时间换算到主控 TimeUs 域，原值、源 epoch、时钟不确定度与原始载荷 CRC 留在 RemoteStatus。没有同步或已过期则清 VALID，不拼造远端 raw IMU/温控/full Snapshot。

Stream 的 104 B 显式线记录保留完整 q、Euler、accel、gyro、weights 浮点值、来源/年龄/序号/有效性和 phase，以 48/49 两种 type 各传 52 B，加 12 B 公共头组成两个 DLC64 帧。两片共享独立 transport token 和 session，完整后才交给 INS 原子发布；源 sequence 未变化也照常传递失效状态。Router 每周期只捕获最新一致状态，同一对帧期间不重新采样，没有追赶历史 FIFO。半包从首片入队起 5 ms 过期；重复、倒序、半包和临时发送拥塞按样本处理，不关闭健康 RouterLink；真正故障清两端半包并撤销远端 VALID。

VT03/VT13 服务通过同一 manifest 声明一个双向 Packet 端点。Packet 的 channel=0、entity 独立，描述保存协议种类、Router 物理 UART 编号和双向标志；UART 号不参与 CAN bus mask、后端恢复或电机 STOP。Router 服务启动时预留候选串口及所需资源，首个成功提交的映射选择实际端口并由服务激活；重连沿用已冻结映射，不重新分配端口。UART7 的 RS485 通路不用于此双向协议。公共接入由 RemoteControl/VideoLink 服务提供，RouterLink 私有绑定不是应用插件接口。

协议 v5 的 type 50 传送完整协议包：12 B 公共头含 session 和独立 16 位 packet token，5 B 分片头为 record tag、从零开始的片号、完整包长 u16LE、源端队列年龄 u8，余下最多 47 B 为连续载荷。21 B 遥控帧占一个 DLC48，39 B A5 下行占一个 DLC64，309 B A5 上行占六个 DLC64 加一个 DLC48。两侧各有四项 TX 和四项 RX FIFO及一份 309 B 重组区；完整包收齐前不交给服务，也不把缺片后的字节拼成另一包。片序可乱序，重复片内容必须一致；旧 token、冲突、过期、队列满均有独立计数。包龄上限 50 ms，重组另有从首片进入 RX 队列起 20 ms 的期限；接收年龄累计源端等待和接收排队，不能作为线级时间测量。

Packet 只在 business_ready 且会话/代次一致时入队、发送和交付。CAN worker 只做有界复制，InputIO 才解析 VT03、发布 Input、派发 Message 或写 UART；不会在 CAN 临界区调用应用消息处理器。故障清 TX/RX FIFO 和半包，新会话不重放旧消息。成功写入只表示本地软件入队；协议不新增 ACK 或重传，不能由此推断 UART 已完成或远端业务已执行。遥控相对量及按键事件保持逐包 FIFO，不用最新状态覆盖。

链路复用保留控制器的原生 TX worker，不新增线程；RX worker 向 16 项 FD 接收队列复制帧并唤醒它。最多两个链路帧进入硬件在途，真实原生完成事件归还额度。协议超时独立于 TX 投递推进，硬件满时仍检查心跳和事务期限。专用 RouterLink 不分配该通道原有的 64-slot 普通 FD heap 队列。每轮最多投递两个帧，控制包优先，其后低速测时/回执，再在一对姿态片与一包 Classic 聚合之间轮转；已经开始的姿态对尽快完成，有电机积压时下一对之前给 Classic 一次机会。故障 STOP 在普通发送调度前提交，Stream 不进入停止白名单。此调度边界不是 CPU 或线缆硬实时保证。

Packet 只使用上述控制、测时、电机和 INS 都暂时没有待发包后的剩余硬件额度，每毫秒最多一片；不会为大包连续占用七次投递。其带宽上限不是吞吐保证，持续高优先级饱和时允许 Packet 到期或返回满，保持原电机/INS 调度，不因单个 UART 包丢失触发整个 RouterLink 重连。物理 UART 已进入发送的字节仍无法随链路故障撤回，服务层负责停止/清理未开始的旧发送。

业务使用 12 B 公共头、1 B 记录数，每项为 `tag:u8 + source_sequence:u16 + age_ms:u8 + device_generation:u32 + payload[length]`。三项 8 B 记录共 61 B，补零至 DLC64；短记录最多四项，同实体在一包中至多出现一次。已知项的过期、旧代次、内容非法或下游拒收只丢该项，其他合法项继续处理；未知标签、截断或无法确定边界仍拒收整包。DJI 原生组帧在主控按各注册 slot 拆成独立项，Router 按 slot 合并；一项失效只置零自己的 slot，保留其他设备的新鲜命令。

事件有 8 项队列和一个待确认槽，每 5 ms 重试，受 100 ms 总等待和 20 ms 样本期限约束。成功 ACK 仅表示下游软件接纳；显式拒绝使用独立 EVENT_REJECT，重复事件重复其终态，不在恢复后补执行。已尝试事件超时表示结果未知，仅复位对应实体；从未尝试就过期的排队事件只计失败，不复位无关实体。周期 TX 的 `max(100 ms, 5 × period_ms)` 租约在合法新样本到达时刷新，与下游 Post 成功分开；单项租约失效仅关闭对应实体，不能因队列背压重置整个 RouterLink。

旧样本、过期、反馈源序号缺口和队列溢出本身不直接关闭 RouterLink。RX 包/Router 反馈 FIFO 满时丢最旧保留新项；主控命令队列满拒绝接纳，下游拒绝周期命令时计数丢弃。反馈缺口先通知匹配 adapter 重建基线再交付新样本，不清控制目标：DM 从当前映射角重新累计，DJI 重建前值，LK 等新 `0x92` 恢复多圈有效性；不能恢复漏失的圈数。

板间控制器、会话或协议的全链故障仍清传输队列和远程目标，以新会话重连。原生下游 bus-off/不可用或持续 20 ms 有硬件待发但无完成时，仅隔离对应物理总线：先关准入、清软件队列、请求硬件取消，等待 TXBRP 真正清空；随后逐个发送冻结 STOP 探测，仅对应新 TX slot 的 TXBTO 成功且 TXBRP 清除才算发送完成。探测失败再次取消并退避，VT/INS 与其他总线不等待该总线恢复。ACK 不能证明某台电机在线；各 adapter 的反馈 online 保持独立。CAN4 尚无等价的硬件 FIFO 取消/完成屏障，实体隔离后保持关闭至重启，不承诺撤回已进入 SPI/MCP 的旧帧；已上线原生帧也不能撤回。

低速软件测时每 100 ms 估算两板 TimeUs 偏移/RTT，300 ms 无更新失效；每记录约 16 个样本抽取一份 Router 回执，64 项 trace 可通过 `SRNOS_CANRouterLinkReadTrace()` 独立游标读取。命令延迟截至下游软件接纳，反馈延迟截至主控回注入；排队、抢占、不对称路径与时钟漂移影响估计，uncertainty 不是硬件证明上界，不参与电机 TTL 或 RouterLink 业务门控；远程 INS 使用该映射换算时间，未同步时姿态无效。细节见协议专题。

Router 的下游 RX 由链路单点观察并导出，不安装本地电机 adapter；物理 core 的 `rx_no_subscriber` 因没有本地订阅而递增，不代表链路丢帧。导出/交付数量和缺口应结合 `SRNOS_CANRouterLinkStatus` 与主控 remote channel 统计读取。READY 前收到的下游反馈不会补发。

四个本地 context 保留 64 adapter、64 route、64 one-shot 和 24 group 容量，位于启动显式清零的 ITCM。远程共三个普通 BSS 槽，默认每槽 16 adapter、32 route、16 one-shot、4 group，不因 detach 改变映射。`SRNOS_CAN_REMOTE_MAX_ADAPTERS`、`SRNOS_CAN_REMOTE_ROUTE_CAPACITY`、`SRNOS_CAN_REMOTE_ONESHOT_Q_LEN` 允许 1～64，`SRNOS_CAN_REMOTE_GROUP_SHADOWS` 允许 1～24；可通过统一配置头覆盖，增容须查 map。manifest 64 条包含 STOP、Stream 与 Packet，Record 仍为 20 B 内存/16 B 线记录，静态容量不按实际数量分配；新增能力后须重新核算，不能沿用旧 RAM 数字。

`SRNOS_CANRouterLinkGetStreamStatus()` 独立提供完整样本/分片计数、token、session、原始 104 B CRC、丢弃/非法/半包超时与请求周期；完成传输不表示姿态 VALID。`SRNOS_CANRouterLinkGetPacketStatus()` 独立提供选定 UART、队列深度、完整包/分片计数、会话/代次、过期/满/非法/重复/乱序与复位清理计数；rx_packets 是完整包进入服务 FIFO，不是消息 handler 或 UART 完成。`SRNOS_CANRouterLinkGetTraffic()` 独立返回 raw DLC 0～15 的累计 TX/RX 帧数，包含控制、Classic 聚合、姿态流与 Packet；TX 是硬件接纳，RX 是 RouterLink 地址帧被 worker 观察，计数不包含硬件自动重发和错误帧。按有界窗口作无符号差值，配合双方统计核算负载，不把它当示波器。

Packet 的 READY/session 入口门控拒收发生在包通路接纳之前，只计入 `RouterLinkStatus.session_rejects`，不会增加 Packet 的 rx_frames/dropped；该 RouterLink 计数还包含其他业务类型，不能直接当作完整包数量。`reset_dropped` 只数本地显式清除的 TX/RX 队列对象和半包，不涵盖故障期间未进入队列、另一端已发出或尚未感知故障而被拒收的数据。因此 dropped/reset_dropped 为零或很小不等于端到端零丢；跨故障应按双方会话、生产/接纳/消费序号与服务及 UART 完成统计核对，旧会话业务不重放。

完整包的私有读取上下文同时提供累计软件年龄与本机 `received_ms` 估计，二者由同一次 `SRNOS_TimeMs()` 取样形成。服务使用该时间发布 Input 或 Message，不以更早的周期起点重新减去年龄；读取与消费不会延长包的有效期。软件年龄保留发送端与接收端的排队时间，不是硬件采样时间或端到端延迟上界。

协议字段、冻结/故障边界和 1M/5M 带宽公式见 [FDCAN Router](../../../Docs/FDCANRouter.md)。VT03/VT13 的完整协议包使用上述双向 Packet 通路；以太网 SirinRMT 转发、完整带宽准入和微秒聚合尚未实现。两侧必须同时使用协议 v5；具体服务集成、编译与板测结果只记录在 CHANGELOG。

## 毫秒时间基准

CAN1–4 的 Classic/FD 路由、adapter `on_rx/poll_tx/tick`、发送 TTL 和重试使用公开 `SRNOS_TimeMs()`（FreeRTOS 1 ms tick）。调度前为 0，32 位自然回绕；backend 绑定前后保持同一原点。本地 `on_rx` 时间是软件分发时间，不是帧在线缆上的到达时间；远程回注入使用本地接收/处理时刻减去已知毫秒软件年龄，仍不是同步的源端硬件时间戳。SDK 电机 `last_rx_ms` 可直接与应用 `SRNOS_TimeMs()` 比较；应用自己调用解析或 tick 时也须使用此时间域。HAL/TIM7、DWT `TimeUs` 和独立诊断/日志时间不保证同原点，不能混减，也不能用固定启动偏移补偿。

## 启动模式与 FD 接口

四路控制器分别通过 `SRNOS_SystemConfig.can[channel - 1]` 在 `SRNOS_ApplicationConfigure()` 中声明。默认全部为 Classic、仲裁速率 1 Mbit/s、`data_bitrate=0`、`brs=false`。每路只选择 Classic 或 FD；启动校验后冻结，无运行期切换、重绑定或 SirinLink 改写。`Controller.h` 提供配置校验和冻结配置副本查询，冻结前查询返回 false。最终配置与订阅/adapter 类型不匹配时拒绝启动；恢复只使用冻结配置。

| 配置 | 支持范围 |
|---|---|
| Classic 仲裁速率 | 125/250/500 kbit/s、1 Mbit/s；原始 Classic API 支持这些速率，现有电机等 adapter 仍仅允许 Classic 1 Mbit/s。 |
| FD 仲裁速率 | 125/250/500 kbit/s、1 Mbit/s。 |
| FD 开启 BRS | 应用显式填写数据速率 500 kbit/s、1/2/4/5/8 Mbit/s，且不得低于仲裁速率。 |
| FD 关闭 BRS | `brs=false` 且数据速率必须等于仲裁速率。 |

应用通过 `SirinEmbedOS/IO/CAN/FD/CANFD.h` 注册原始订阅、提交 one-shot 与读取统计，业务编码、分包和协议由应用定义。每路普通 FD 固定 32 个订阅、64 个待发槽，独立于 Classic adapter/group 调度；被 RouterLink 独占的通道使用前述私有有界路径，公共接口返回 RESERVED。订阅/退订只在配置阶段进行；RX 回调在对应原生 RX worker 或 CAN4 统一服务线程、core 锁外执行，必须有界且不可阻塞，帧指针仅在回调期间有效。任务上下文的 `SRNOS_CANFDPostOneshot()` 复制帧，返回 OK 只表示软件接纳；优先级数值小者先发、同级 FIFO，TTL 为 0 时使用 20 ms，否则允许 1..INT32_MAX ms。

TTL 约束软件队列等待，在进入 backend 提交前检查；不取消已开始的 SPI/HAL 提交，也不约束硬件 FIFO、仲裁与重发延迟。CAN4 提交可能等待共享 SPI，TTL 不是线缆上的硬截止。`tx_complete_events` 在原生控制器按 TEF 完成帧计数；CAN4 未启用 TEF，当前 backend 不累计该字段，不能用它推导逐帧交付量。

`SRNOS_CANFDFrame` 的 FDF 隐含为 1，长度必须精确取 0..8、12、16、20、24、32、48、64 B，不补齐非法长度或截断 payload；即使只有 0..8 B 仍是 FD。EXT 区分标准/扩展 ID；发送 BRS 必须等于冻结配置，ESI 仅供接收且禁止应用发送，FD 不支持 RTR。RX 保留实际 BRS/ESI，因此接收 BRS 可与本路发送策略不同。两种软件 RX 通路严格互斥，短 FD 不进入 Classic 回调，Classic/RTR 不进入 FD 回调。FD 收发正常计数，但跳过只容纳 8 B 的 Classic payload 调试日志。

原生 FDCAN 使用 PLL2Q 80 MHz。三路各占固定 `0x300` word Message RAM 窗口：Classic 实占 232 word，FD 实占 676 word；FD 每路 FIFO0 8 项、TX FIFO 28 项、TX event 8 项，payload 64 B，关闭 FIFO1 和专用 RX/TX buffer。CAN4 的 MCP 保持 40 MHz 与 SPI 10 MHz，Classic 为 32 RX＋32 TX、8 B（1024 B RAM），FD 为 16 RX＋12 TX、64 B（2016 B RAM）；TXQ/TEF/RX timestamp 关闭。CAN4 仅接受已冻结配置，并在启动配置与最终工作模式分别最多读取 20 次 OPMOD，确认成功后才发布 worker 句柄；细节见 [MCP](../../Devices/MCP2518FD/README.md) 和 [Board](../../../Board/README.md)。

## 托管线程

| 任务 | 数量 | 每任务栈 | 优先级 |
|---|---:|---:|---:|
| `SRNOS_CAN1_RX/TX`、`SRNOS_CAN2_RX/TX`、`SRNOS_CAN3_RX/TX` | 6 | 4096 B | 48 |
| `SRNOS_CAN4`（收发共用） | 1 | 4096 B | 47 |

这七个线程默认由内核从 heap_5 创建。设置 `SRNOS_CAN_TASKS_DTCM=1` 可将栈与控制块固定在 DTCM，共用 29,456 B。该选项只影响线程存储，接收环、路由表和 DMA 缓冲各自的位置保持不变。见[内核预算](../../Kernel/README.md#有界资源与预算)。

原生 RX 每轮最多 32 帧，逐槽分发，满批次保留就绪事件并 Yield，空闲等待通知。CAN4 的收发批次和 5 ms 兜底见下文。等待位于周期统计之外，处理期间的 I/O、抢占和中断计入墙钟。应用回调与 TLS 还会消耗任务栈，栈容量不能代替实测水位。

TX 入队与完成通知立即唤醒，无 adapter 和排队项时永久阻塞；仅有排队 one-shot 时按其最早过期点等待。CAN4 查询 FIFO 或提交帧发生 SPI 错误时，失败不一定产生后续 CAN 中断，因此为仍在排队的请求设置 1 ms 重试截止点；持续错误也受原 one-shot TTL（默认 20 ms）约束，队列清空后不再重试唤醒。真正的硬件 FIFO 满仍等待 TX 中断或 TTL，不增加原生 CAN 的固定重试。存在 adapter 的 tick/poll_tx 时仍保留 1 ms 工作节奏，因为原合同的 urgent poll 没有额外 ready 通知，不能只按周期发送间隔休眠。该 1 ms 是已注册业务的工作合同，空配置不再周期唤醒。

原生和远端 Classic 发送线程在同一毫秒内只执行一次适配器 tick。完整扫描周期任务后，本毫秒内的新唤醒仍检查 one-shot 和紧急命令。达到批次上限或重置远端设备时允许重新扫描。RouterLink 主控由同一线程提交和发送远端命令，外部入队、接收和硬件发送完成仍可唤醒线程。

父项目仅包含公开的 `Channel.h`、`RouterLink.h`、`Controller.h`、`Router/CAN.h`、`External/ExternalCAN.h` 或 `FD/CANFD.h`。worker、ISR 和冻结/启动装配声明位于私有头；GetStats(ch, out)/GetStats(dev, out) 在任务上下文返回调用者拥有的副本，禁止缓存旧版本内部统计指针。原生诊断与调试观测符号统一 SRNOS_ 前缀。

原生 RX/TX 通知的头文件声明必须是普通外部声明，只有 FDCAN.c 的默认定义使用 weak；router 提供强实现。若将 weak 放在共享声明上，C++ router 的实现也会继承弱属性，链接器可能选中空实现，造成硬件收帧而 RX 线程永远不醒。

## 内存归属

本地 Classic 每路固定预留 64 个 adapter 槽和 64 个 RX 路由槽，远程默认分别为 16 和 32；原始订阅与 adapter 共用 RX 槽。注册只占已有槽，不按协议数追加 heap；设备对象、应用缓存与增容另占 RAM。应检查 Attach/Subscribe 返回值，不能把固定上限当成所有注册一定成功。

Classic CAN Router 为四个本地通道保存静态存储，包含通道路由、adapter、one-shot 队列、group shadow、发送暂存与统计，实际字节数随公共 ops 与容量配置变化，应核对目标 map；通道 1..4 映射到索引 0..3，通过 `SRNOS_ITCM_BSS` 放入 ITCM；SDK 在 ApplicationConfigure/总线注册之前清零。禁止全局构造中访问该专用状态。FD 每路 32 个订阅、统计与 backend 元数据保留在普通 D1 BSS，支持 heap 建立前的配置注册。64 个 TX 槽及其索引仅为冻结成普通 FD、未被 RouterLink 占用的通道在 SDK 启动阶段各分配一块 heap_5 存储；Classic 与专用 RouterLink 通道不占这块 FD TX 存储。预算按实际私有存储大小加每次分配 32 B 裕量计入 `SRNOS_SystemHeapBudget()`；每次分配前以同一预算检查 heap_5 最大空闲块。此检查仅在 heap 已建立、调度未启动且 ISR 禁止分配时执行；32 B 覆盖当前 8 B 块头、8 B 对齐及不拆分的尾部余量。容量不足时先回收本次已分配块再阻止继续启动，避免不可返回的 malloc-failed hook 先于清理触发；全部分配成功才发布就绪。成功分配存续至固件结束，收发路径不再分配。Classic 使用七个 worker（见上表），原生 RX 环每槽 76 B，默认每路 128 槽，留一个空槽区分满与空。三路共 29,184 B 帧存储，另计索引和对齐。原生 RX 环保留在 DTCM，SPI/DMA staging 仍在可达 SRAM，软件上下文不是 DMA 缓冲。

## 调度与恢复

RouterLink 使用独立的 16 帧接收队列。接收线程在临界区内直接写入队尾，满时丢最旧帧并累计 `rx_overflow`。从空变为非空时在退出临界区后通知 TX。TX 每轮最多接收 16 帧，等待前检查剩余队列，有积压时等待时间为零，空闲时保留 1 ms 服务上限。其他发送和故障通知保持独立。Release 对 RouterLink 协议与服务源文件使用 `-O2`。

P0 为 CAN1/2/3 收发与 BMI/LSM/INS（Realtime / 48），P1 为 CAN4 收发及 UART 的 Serial/RC/Referee/RS485 worker（High7 / 47）。共享 SPI4 分发者保持 Realtime1（49），I2C4 保持 High6（46）。NVIC 的 FDCAN1–3、IMU EXTI9_5、SPI4 及其 DMA 为 5；MCP EXTI15_10、五路 UART IRQ 及十路 UART DMA IRQ 为 6。CAN4 使用一个 4 KiB 服务线程。CAN 回调必须有界、不可阻塞；永久高负载仍可能挤占较低优先级任务，不能仅凭优先级声明实时保证。

RX/TX 使用 FreeRTOS 直接任务通知 index 0，Kernel 生命周期控制使用 index 1；ISR 直接唤醒对应 worker，无 Timer daemon 中转。CAN4 单线程保存初始化前 pending 位，并接收 RX/TX/共享 INT；初始化成功才发布句柄，失败不留失效任务引用。通知位可合并，帧仍由 FIFO/ring 保存。原生 TX 每批完成只通知一次，但逐帧完成计数保持。

原生 RX ring 采用单生产者/单消费者 acquire/release 发布；满时丢弃新帧并计数，ISR 不推进消费者索引。ISR 只处理入口看到的 FIFO 数量，持续到达由后续 IRQ 承接；worker 读取本轮写索引后逐帧处理，回调返回才归还该槽，每轮最多处理 32 帧。分发期间到达的帧通过后续通知继续处理。冻结路由表按 ID 二分后直接遍历，不逐帧复制订阅表或进临界区；冻结前保留快照路径。TX 无 adapter 时只处理 one-shot，group scratch 按实际使用初始化。自维护 CAN/SPI 热路径在 Release 使用 -O2，具体文件由 SDK CMake 配置。

CAN4的状态/UA读取、RAM操作与UINC合并为每帧一个私有SPI序列，各物理事务之间仍允许IMU优先插入。错误恢复、诊断和回调统一由P1 `SRNOS_CAN4` 执行，应用回调必须有界且非阻塞，不持设备锁。

Bus-Off 由 HAL_FDCAN_ErrorStatusCallback 接入，ISR 仅记录并唤醒 TX worker。常规恢复等待 100 ms，取消旧硬件 TX（最多 10 ms），Stop/Start 后最多等待 100 ms 确认，三次失败后隔离。普通 CAN 保持隔离至重启；RouterLink 可对板间控制器及冻结的原生下游，在耗尽后等待 250 ms 再排程同一配置恢复。私有 Retry 调用由 RouterLink 在短 CAN BASEPRI guard 中完成，不跨 HAL 持锁，不恢复启动配置错误。真实 HAL_Stop 超时置 HAL ERROR 后仍可能持续失败，当前不完整 reinit。隔离时软件 TTL 仍推进；TXBRP 查询用于判断取消完成，不是物理交付证明。物理断线/bus-off 的取消和重入边界仍须对应板验，不能由 CPU 暂停恢复推断。

## CAN4 单线程服务与预算

原生CAN1/2/3保留六个P0收发线程，CAN4使用一个P1/4KiB `SRNOS_CAN4`。正常按4RX/4TX交替，RX状态达到半满时按8RX/1TX交替；每帧检查通知。达到32帧或1ms后保留就绪状态并Yield，无固定延时；空闲原子等待通知，5ms兜底。TX完成后再次检查RX，避免只依赖一次边沿。SPI暂时失败/硬件满采用有界重试，仍保留软件TTL。

私有Classic/FD TX步进每次最多尝试一帧。Classic已poll出的item、周期游标、group合并和shadow保持到下一步；每周期one-shot优先预算16帧后允许adapter运行，避免持续one-shot使adapter饥饿。原生批量TX保持原行为。步进状态位于普通 D1 BSS，不进行运行期分配。

FD原生仲裁采样点80%，数据段≤4M为80%、5M为75%、8M为80%；TDC偏移继续由数据TSEG1与分频计算。Classic 使用冻结的仲裁时序，CAN4 FIFO 容量见前述硬件配置，SPI4 为 10 MHz。

CAN4 不在每次唤醒额外读取 CiINT。保留ABI中的CiINT派生调试字段（module_events、last_int_flags、rx_irq_no_rxif、tx_irq_no_txif）及core的tx_complete_events在该backend不累计；原生CAN仍保持原统计。CAN4应使用硬件引脚IRQ计数、rx_frames/tx_frames、真实FIFO溢出/错误与协议端到端确认观测，不能将tx_frames（提交或在途接纳）当作线缆交付。

## Classic 原始接收示例

在 `ApplicationConfigure` 中注册，随后配置冻结。下面是 C 接入片段；回调运行于高优先级 CAN worker，示例不在回调里打印、等待或触发控制输出。

```c
#include "SirinEmbedOS/IO/CAN/Router/CAN.h"
static void receive_status(SRNOS_CANChannel channel,
                           const SRNOS_CANFrame *frame, void *user) {
    (void)channel; (void)user;
    if (frame->dlc != 8) return;
    // 在这里做有界解码或复制；frame 指针仅在本次回调内有效。
}
int register_status_receiver(void) {
    const SRNOS_CANRxFilter filter = {0x321, 0}; // 标准数据帧
    return SRNOS_CANRouterSubscribeRaw(SRNOS_CAN_CH_NTFDCAN1,
                                      filter, receive_status, 0);
}
```

Classic 任务侧一次性发送使用 `SRNOS_CANRouterPostOneshot()`，返回成功只表示复制入队；发送完成和外部 ACK 需要相应观测。 帧与过滤器 flags 仅允许 EXT，标准 ID 不超过 0x7ff、扩展 ID 不超过 0x1fffffff；帧 DLC 为 0..8，不支持 RTR。非法 ID/flags 返回参数错误，不截断为另一个目标。one-shot 的 TTL=0 使用默认 20 ms，正值限于 1..INT32_MAX；只约束软件等待，不撤回已经开始的硬件提交。adapter 原始帧遵守同样校验，组帧还要求 slot 0..3 和明确 BE/LE endian，非法项以 DROPPED 回报。电机 adapter 示例见 [Motors](../../Devices/Motors/README.md)，FD 完整接入见 [CANFD 示例](../../../Examples/CANFD/README.md)。业务使用同一 SDK 毫秒时钟，按新鲜度判断反馈。

吞吐评估须按实际 ID、长度、BRS、仲裁/数据速率、填充和重传计算占用；通道合计 3 kHz 不表示支持 333 µs adapter 周期。四路并发能力不能由单路测试推导。增加容量后重新检查 map，ITCM 超量会链接失败，不会静默回落到 D1。

## 原生维护探测（内部）

Native 私有接口 `SRNOS_FDCANTryTxProbe(bus, frame, &token)` 与 `SRNOS_FDCANProbeCompleted(bus, token)` 供 RouterLink 的原生 Classic CAN1～3 维护状态机使用，不是父项目发送入口。调用者在任务上下文持短 CAN BASEPRI guard，先关闭该物理总线普通发送准入、清除旧软件工作、确认旧 TXBRP 全清；探测期间保持独占，不能让其他提交复用 token 对应的硬件槽。

TryTxProbe 复用冻结配置及原有 Classic 发送校验，仅接纳合法标准/扩展数据帧，拒绝 RTR、FD、CAN4、未就绪或仍有旧 pending 的情况。成功返回单个硬件 buffer 位 token，只代表已提交；失败清零输出 token，但不证明硬件为空。调用者负责超时、退避与取消后等待；取消请求或软件 TTL 到期均不是发送完成。

ProbeCompleted 仅在该 buffer 的 TXBRP 已清且 TXBTO 已置位时返回 true。新 TXBAR 请求会清其 TXBTO，因而在独占槽的前提下可区分本次完成与旧累计 TEF 事件；依据 [Bosch M_CAN 用户手册的 TXBAR/TXBTO/TXBCF 合同](https://www.bosch-semiconductors.com/media/ip_modules/pdf_2/m_can/mcan_users_manual_v331.pdf)。token 不含软件 generation，复位、已取消的维护轮次或槽复用后必须丢弃。发送完成表示 CAN 总线上成功发送，不代表目标设备反馈在线或执行器执行；设备状态仍由匹配反馈独立确定。

该 helper 不调整线程、重试参数、IOC、控制器模式或内存段，也不提供 CAN4 的硬件撤销保证。MCP 的 SPI 提交 pending、清 TXREQ、硬件 FIFO 清空及真实发送是不同事实；不能根据原生 buffer token 推断 CAN4 旧队列已清。
