# Changelog

## Unreleased — 2026-12-26

- RouterLink 使用两个固定电流计绑定槽，按标准 ID 分发，保留主从协议 ID 和冻结约束。主机测试覆盖双 ID、注册冲突、冻结、超时与收帧隔离。未编译固件，未上板。

## Unreleased — 2026-12-25

- RouterLink 增加启动期单个电流计接收绑定，保留两个协议 ID 与公共收发限制。主机回放检查注册冻结、拒收和队列隔离，未实测整车总线负载。

## Unreleased — 2026-12-22

- Classic Router 在 Debug 构建提供调用期间的临时接收观察，供未知 SID 的设备调试使用。观察结束与接收回调互斥，冻结路由与原有分发统计不变。主机回放覆盖普通订阅共存和退出清理，Minimal 三种角色 Debug 及 OFF Release 构建通过，未实测总线时延。

## Unreleased — 2026-12-20

- 支持将七个 CAN 线程的栈和控制块固定在 DTCM，优先级和收发流程不变。已核对两种构建的静态地址及板端失能时的电机反馈，未测满载时延和栈水位。

## Unreleased — 2026-12-17

- 原生 RX 槽从 108 B 缩到 76 B。ISR 保留标识符、DLC、HAL 帧属性及负载，worker 在回调返回后归还槽位。每路仍是 128 个槽，最多缓存 127 帧，每轮最多处理 32 帧。
- RouterLink 直接填写接收队列，仅空队列第一次入队触发 TX 通知。若一次服务结束时仍有积压，下一轮立即处理。协议与服务源文件在 Release 使用 `-O2`。
- Debug 和 Release 离线验证覆盖三路满环、回绕、处理期间到帧、Classic 和 FD 标志与长度校验，以及双端突发收包、溢出和恢复。当前版本尚未上板。
- Classic TX 按毫秒合并 tick 和已完成的周期扫描，保留 one-shot、紧急轮询及未完成批次的重试。内置电机按输出能力跳过无效轮询和重复清零。
- RouterLink 每帧只解码一次头部，按冻结清单缓存设备范围、流周期和包端点。每个新会话重建设备状态，主控发送线程向内部队列提交后直接进入发送阶段。
- ARM 模拟对照覆盖同毫秒重试、批次上限、两端新旧固件四种组合、超时重连、设备隔离与确认、姿态和 309 B 双向分片。比较的帧序列一致。未实测仲裁、抢占和总线时序。

## Unreleased — 2026-12-13

- 合并 RouterLink v5 双端实现，协议版本和报文布局不变。OFF 构建排除协议引擎、远端路由表、桥接服务和专用启动分配。MASTER 仅保留主控资源，ROUTER 使用下游通路。
- Minimal Debug 三种角色的 D1 链接占用依次为 OFF 299456 B、MASTER 323808 B、ROUTER 314752 B。ITCM 分别为 51168、55264、51168 B。OFF 的 Debug 和 Release ELF 未发现专用状态、缓冲区或启动符号。这些数据是链接占用，运行期高水位待实测。
- 主机检查覆盖角色冲突、通道独占、v5 握手、重传、重启和旧帧拒收。未进行双板复测。

## Unreleased — 2026-12-05

- 加入主控 v5 握手、启动映射、远程通道、反馈分发、按设备复位与已冻结映射重连。

## Unreleased — 2026-12-02 会话内设备代次

- 修复只重启 Router 后主控沿用旧设备高代次/blocked，导致新 RouterLink 已 READY 而设备永久等待的问题。新会话首次 READY 根据冻结 manifest 重建设备 generation、门控和握手状态，全链 RESET 立即清旧 device_pending；新会话代次从 1 开始，本机 reset/reject/eventfail 累计数保留。原生下游取消/STOP 探测与 CAN4 闭锁保持，仍故障总线在新会话重新施加 BUS 隔离，不以重建状态绕过物理完成屏障。
- `AcknowledgeDeviceReset` 增加必需的 session 参数，VT 及父项目正常/观测消费者传递 `event.session`。确认还要求该消费者已确认当前全链 RESET、实体确有 pending，防止旧会话同设备代次的迟到本地 ACK 误开放新状态；GetDeviceStatus 在当前会话实体尚未建立时返回 false。v5 线格式不变，公开函数签名需要完整重编。
- 当前实际源码在严格告警、ASan/UBSan 下通过 5 项定向会话回归：两侧分别重启、同冻结 manifest、迟到旧会话业务/控制消息、同代次旧本地 ACK、物理 pending 保留及重复 publish 幂等。原隔离套件扩为 22 项并通过，包含跨会话 CAN4 继续闭锁；186 项公共头 C11/C++17、16 项 VT 与 legacy 差分、16 项 Packet（含 30000 畸形片段）及 OBS 的 IMU 开/关 ARM 编译均通过。
- 两父独立恢复固件与 Minimal 全量编译无告警，保留电机映射、USART6、每周期零给定和 CDC DEV 观测。新增 session 标记本体 8 B，最终 D1 Router 312864 B（较首轮增加 32 B，含对齐）、主控 312896 B（对齐后不变）；ITCM 55424/55456 B、线程/heap 预留和 RouterLinkService 472 B 静态栈保持。恢复固件 Flash Router/主控为 402976/406272 B；Minimal D1 为 324192/327680 B、余 3488 B。首轮固件及连续板测证据保留，修复后的单侧复位连续验收待独立板测，不并入先前稳态窗口。

- 会话恢复修正版实板完成首次启动、仅 Router 重启、仅主控重启三种场景，分别采样 75/45/65 s。每段去除前 5 s 后两侧设备 generation 均为当前会话的 2，CAN2 未供电设备持续隔离，RouterLink READY、VT 约 71 Hz、INS 500 Hz、零指令；流丢弃/无效/重组超时和百毫秒输入间歇无新增。主控重启后 Router 首摘要有 1 条已拒绝设备样本，稳态不再增长。全链复位期间的预期业务中断不作为稳态零丢弃；物理多电机同组和重新供电恢复仍未验。

## Unreleased — 2026-12-02 v5 设备与下游隔离

- 设备反馈 offline 保持各 adapter 独立判定；物理下游不可用或有硬件 pending 且 20 ms 无完成只隔离该 bus，不再阻塞板间 READY/重连、VT/INS 或其他总线。关普通准入、清软件队列、abort 确认 TXBRP 清空，再以本次新 slot 的 TXBTO 确认冻结 STOP 探测；无 ACK 持续有界取消/退避。CAN4 无同等确认取消能力，实体隔离后不自动重开，不能保证撤回既有 SPI/MCP FIFO 内容。
- v5 业务项增加独立 32 位实体代次，8 B 项每包最多三项，短项最多四项；旧代次业务拒绝且不会再次复位当前实体。已知项的过期/非法/拒收逐项处理；DJI 主控拆分 group_slot，Router 合并同组新鲜槽位，单项 STOP/清理只改变自身 slot。原生与远程队列按 descriptor 精确删除 raw 项或永久清对应 group 槽位，保留 peer 的队列、TTL、shadow 和 adapter 状态。
- 合法周期样本到达刷新该实体命令租约，不再以 Post 成功衡量来源存活。租约到期、已尝试事件结果未知或显式 EVENT_REJECT 只隔离对应实体；从未尝试的排队过期事件只计失败。拒绝事件缓存终态，重复请求不会在恢复后补执行，成功 ACK 仍仅表示软件接纳。
- 新增独立 DeviceStatus、DEVICE_RESET_REQUIRED 与 AcknowledgeDeviceReset；每个 Master 消费者只清相关设备控制状态，确认后由设备代次消息完成屏障，最终开放前再次清对应 adapter。VT 消费者仅确认设备事件，不清 Input/Message；全链故障仍执行原 RESET。已有 RouterLinkStatus 和 Health 布局保持，CANRouterLinkEvent 扩展，SDK/父项目及两端协议须整体重编译，不提供旧 v4 兼容别名。
- 首轮 v5 两父 Debug 固件和独立 Minimal 全量编译无告警；D1 Router/主控使用 312832/312896 B，相比 USBTiming 各增 3648 B，尾余 14848/14784 B。ITCM 55424/55456 B、D2 15296 B、D3 544 B 与 heap 预留保持，无新增线程或运行期 heap；静态栈 RouterLinkService 472 B、remote_push 184 B，不含调用链和异常现场。
- 186 项公共头 C11/C++17 检查通过。实际源码严格告警/ASan/UBSan 覆盖 20 项多实体/slot/代次/长 pending/STOP/消费者恢复、5 项事件终态、36 项 Core/实际 GM6020/本地基线，以及原 16 项 Packet（含 30000 畸形片段）和 16 项 VT 集成；旧 now/新 age 对照仍可复现伪回退，新逻辑保持时间与 epoch。测试仅在本地忽略目录；主机替身与下述板测分别核验，不把替身当硬件完成证明。
- 双 H723VG 使用首轮 v5 固件、保留 GM6020 电机映射，CAN2 上唯一电机未供电；无探针 CDC 采集第 5～125 s 的稳态窗口内，两端 RouterLink 始终 READY、failure=0、generation=1，CAN2 实体保持 generation=2、BUS 原因及一次复位，Router 为 RESET_REQUIRED、主控为 WAITING，未拖停 VT/INS。Router INS 发送与主控接收各增加 59950，dropped/invalid/partial_timeout 与 VALID 下降均无新增；RC 转发与接收各增加 8486，≥100 ms 更新间歇计数和 Input epoch 无新增，USB/日志丢弃无新增。主控反馈 online=0、给定及非零观测计数均为 0；这只证明本地零命令和该窗口的故障隔离，不证明未供电电机执行。多台实物同一 FD 包/同一 DJI 组槽、下游重新供电后的 STOP 完成与安全恢复，以及更长负载窗口仍待板验；后续兼容性临时固件重刷不并入本连续窗口。

## Unreleased — 2026-12-02 原生维护探测

- 新增 Native 私有单帧维护探测 helper，在调用者关闭普通准入且旧 TXBRP 已清的前提下复用 Classic 发送，并返回本次硬件 buffer 位。完成检查要求对应 TXBRP 清且 TXBTO 置位，不使用硬件接纳计数或可能迟到的 TEF 累计数。取消成功与发送成功分开；token 在 reset、已取消轮次或槽复用后失效。
- helper 不拥有超时/退避，不新增状态存储、线程、公共 API、配置或布局；调用者持 CAN guard 并负责独占、取消确认和重新开放。CAN4 不进入该接口，本项不增加其旧硬件 FIFO 撤销能力。
- 实际 FDCAN.c 通过 ST Arm Clang 严格告警单文件编译。当前实际 helper 的主机替身在 ASan/UBSan、C11/Werror 下通过输入/配置/ready/pending 校验、HAL 拒绝、旧完成位清理、等待/取消/真实成功区分、扩展/零字节帧及 32 buffer 位边界检查。替身不模拟实际 CAN 仲裁/ACK/中断时序；完整固件集成和原生下游取消/恢复板测待本轮验证。

## Unreleased — 2026-12-02 Packet 接收时间

- 私有 Packet 读取上下文增加 `received_ms`，使用生成 `age_ms` 的同一次本机时钟取样恢复原包时间估计。服务不再混用周期起点与稍后读取的年龄，读取不会延长包的有效期。公共 API、v4 线格式、队列与调度不变；该字段占用上下文原有尾部填充，ARM 结构仍为 24 字节。
- 实际源码在严格告警与 ASan/UBSan 下通过 16 个既有 Packet 场景及新增 PacketRead 检查：同源时间跨读取时钟保持、32 位回绕、49 ms 保留与 50 ms 过期。RC/Message 的 15 个主机集成场景通过，含同周期多包伪时间回退复现及修复对照。ST Arm Clang 完成 RouterLink/VT03 两个实现编译与上下文 24 字节、时间字段偏移 20 的静态断言；完整固件集成与板端调度待本轮实板验证。

## Unreleased — 2026-12-01 v4 双向协议包

- 双板启动观测暴露主控尚未完成 reset 消费者确认时 Router 已开始发布输入的间隙。Master 现在在全部消费者 ACK 当前 generation 前暂缓发送 ACTIVATE，READY_ACK 到达后可立即开放接收；初次启动与重连共用屏障，不改 v4 线格式、队列、线程或静态内存。等待中仍执行 RX、Tick、STOP、恢复及原 3 s 事务期限，worker 保持 1 ms 等待。Router 全局转发合同不变，各服务保持自身清理/硬件门控。追加延迟 ACK 启动/重连（120 ms 阻塞且首包紧随 READY_ACK）、未确认 3 s 超时共三组检查，通过严格告警及 ASan/UBSan；原 49 个 runtime、32-adapter 容量和 13 个 Packet 场景再次通过。
- 双 H723 实测修复后的首次启动至排空 RC、Message、反向 Packet 与 UART TC 累计对齐，电机零指令/反馈和 INS 并行稳态无新增传输错误；暂停 Router 后主控失效清理，恢复新会话与输入 epoch。保持 Router 运行时更换 Master 请求 UART8 被 MapChanged 拒绝、原 UART9 映射保留；重启两板后，同一 Router 固件首次选择 UART8 并双向运行。数量、占线模型、故障期拒收和观察器覆盖边界见[根 CHANGELOG 的 VT03/VT13 记录](../../../CHANGELOG.md)。本轮未连接 VT 实体，RX 由软件注入，不覆盖 UART RX 电气与外部设备接收验收。
- PacketStatus 公共注释与 README 明确入口 READY/session 拒收只归入 RouterLinkStatus.session_rejects；reset_dropped 只覆盖本地队列/半包清除，二者均不能替代端到端生产、接纳、消费及 UART 完成核对。
- 冻结 manifest 增加独立 Packet 类型，记录 VT03/VT13 协议、Router 物理 UART 号与双向标志；Router 从启动预留的候选掩码中接受首个提交端口，后续重连仍逐字节核对原表。UART7 排除；UART 号不再落入 CAN mask、后端恢复或 STOP 判断。版本升级 v4，两端须同时更新；64 条表、20 B Record、16 B 线记录及原 CAN/INS 队列容量保持。
- 新增单端点完整包通路：每侧四个 TX/四个 RX 槽，每槽 ARM 320 B，另一个 320 B 重组对象；不增加 RouterLink worker 或 heap。309 B 最大包每片最多 47 B，使用六个 DLC64 与一个 DLC48；原 21 B 遥控、39 B A5 下行均单片。收齐后只入队，由 InputIO 执行服务处理，不在 CAN worker/临界区回调业务。
- 完整包累计软件年龄上限 50 ms，首片入 RX 起 20 ms 重组期限；重复/乱序/冲突、容量、过期、会话/代次与复位清空均有界处理。每毫秒最多用剩余额度发一片，原控制/测时/电机/INS 优先级和投递额度不变；拥塞只丢弃该包，不触发电机链路故障。写入成功仅表示本地软件接纳，不新增可靠 ACK/重传，也不声称 UART 已完成；原已在线 UART 字节不能保证撤回。
- 增加独立 80 B `SRNOS_CANRouterLinkPacketStatus`，原 RouterLinkStatus/StreamStatus ABI 保持；DLC Traffic 同时计入 Packet。真实 ARM 编译对象新增静态符号 2998 B（最终段对齐另计）；包通路无新增 heap/线程，不含服务或 UART 首次启用资源。
- 十三组新增主机回归通过严格告警及 ASan/UBSan，覆盖角色/候选掩码/物理编号、20 B/16 B 格式、READY/消费者门控、四槽复制/FIFO/满拒绝、309 B 七片、乱序原子重组、重复/冲突/非法长度/补零、累计年龄/半包期限、时间和 token 回绕、清队列重连、首次选口冻结后拒绝换口、30000 次畸形分片交错及电机/INS并行调度。既有 49 个 runtime 场景及 32-adapter 配置回归通过；真实 ST Arm Clang 单文件编译通过。测试仅在忽略目录，整体固件链接、最终内存和双板结果由本轮集成记录核验。

## Unreleased — 2026-12-01 v3 INS 融合姿态流

- 2026-12-01 双板验证：500 Hz 完整姿态与 500 Hz 零电机指令/约 1 kHz 反馈并行，26.889 s 及重连后 40.736 s 窗口有效读取 100%、流丢弃/错误/半包超时为零；同会话八个 token 的 CRC 一致。Router 暂停使主控失效，自动重连后代理 epoch 更新并恢复。实际内存、软件时间及占线模型的边界见根 CHANGELOG 的 v3 记录。

- 协议升至 v3，64 条冻结 manifest 增加 channel=0、独立 entity 的 Stream 描述；固定 INS kind=1、周期 1～10 ms。Router 以本地融合启用状态验证请求，暂时姿态无效不阻止电机握手；两端须同时升级，v1/v2 帧不接纳。Engine/Record 容量保持，Record 仍为 20 B 内存与 16 B 线格式。
- INS 服务编码完整 104 B 姿态，type 48/49 各传 52 B，加公共头构成两个 DLC64；独立传输 token 与 session 保证完整双片后交付。最新一致副本在两片间保持，源 sequence 未改变时也转发状态撤销；重复、倒序、冲突片、首片入队起 5 ms 半包期限、TX 5 ms 未完成对均按有界策略处理。故障清半包并重置 INS 缓存，重连保持冻结表和新的 token/session 域。
- 复用既有 RouterLink TX worker，控制/测时优先，一对姿态与一包 Classic 聚合之间轮转；故障 STOP 在普通调度之前提交，最终白名单不放行 Stream。新增独立 StreamStatus 与按 DLC 的 Traffic API，计数区分硬件接纳、完整交付和姿态 VALID；原有电机状态 ABI、线程、heap、DMA/ITCM 规则不变。
- 主机 ASan/UBSan 与 Werror 验证 16 个新增 runtime 场景及既有 33 个 HA/电机场景、32-adapter 配置额外回归；纯 Engine 增加 Stream 字段/reserved/容量/冻结/重连/版本隔离，并保留丢包重排压力。已修正半包期限从首片处理时刻改为首片进入 RX 队列时刻。CAN 线时公式及 500/1000 Hz 示例只属解析估算；本项固件构建、最终 map、CPU/栈与双板观测另行记录，不沿用 v2 结果代替。

## Unreleased — 2026-12-01 v2 停止与固定映射重连

- 协议升至 v2，HELLO/CAPABILITIES 携带 boot/attempt/generation；16 B manifest 新增完整静态 STOP 类型，业务和 STOP 合计上限仍为 64。已提交映射在自动重连中保持，配置、身份或映射不兼容不能靠重试绕过。DM Velocity 的 4 B 周期与 8 B 事件/STOP 可属于同一实体；两端须同时升级。
- 故障关闭业务、清队列及电机目标/pending，Router 每 20 ms 投递冻结 STOP 并对最终硬件提交执行完整帧白名单；DJI 零输出、DM 失能和 LK 关闭分别沿用驱动协议。等待至少 50 ms、硬件恢复及取消完成后，以新会话重试同一冻结映射；不能撤回线上已经开始的帧或 CAN4 已开始的 SPI/MCP FIFO 内容。
- 增加最多八个独立消费者的 RESET_REQUIRED/确认合同，初次启动也需复位；全部确认后再次清对象目标，才发布 business_ready。状态 READY 仅表示传输就绪，不等于执行器使能；旧 generation 确认无效，未确认复位不被后续通知覆盖。新增 status/trace 公共类型及 adapter lifecycle ops，父项目须整体重编译。
- 样本过期、旧包、反馈缺口与队列溢出改为有界软处理，缺口仅使匹配 adapter 重建反馈基线，不清控制目标。事件超时、250 ms 心跳失联和已接纳周期指令 `max(100 ms, 5×period)` 租约到期仍触发停止复位；丢失的多圈信息不能恢复。
- RouterLink 对自身和冻结的原生下游可在常规三次恢复耗尽后等待 250 ms 再排程；普通 CAN 维持原有行为，启动配置失败不可重试。重试调用由 RouterLink 短 BASEPRI guard 保护，只更新状态，不跨 HAL 持锁；真实 HAL_Stop 超时置 ERROR 后仍可能持续失败，没有完整 reinit 路径。TXBRP 只读查询用于确认取消完成，不表示送达。
- 增加 100 ms 低速软件时间交换、抽样 Router 回执与 64 项 trace，300 ms 无新同步即失效；只估计两端软件接纳/交付延迟，不用于安全门控或硬截止，uncertainty 非硬件证明上界。复用已有 worker，无新增线程或运行期分配；remote 默认容量修正文档为 16 adapter/32 route/16 one-shot/4 group。最终 ARM ABI 下 RouterLink 静态 BSS 对象合计 7946 B，三个 remote 为 9936 B，四个 local 为 52224 B；专用 RouterLink 继续跳过普通 FD 的 5284 B 保守 heap 预算。
- 编译与主机验证通过：33 个 runtime、36 个 core、三组本地差分、31 项父工程与 184 项公共头检查，包含真实五类电机 lifecycle、Native link/下游重试与既有非 RouterLink 行为、八种 FD/Classic 组合和六类启动配置失败。Minimal Debug/Release 和两个 H723 父工程构建、最终双板烧录回读通过。
- 双 H723 的 CAN1 1M/5M+BRS 与 Router CAN2 GM6020 ID3 实测三条 v2 记录（RX 0x207、TX 0x1FF 槽 2、STOP），反馈约 1 kHz、控制约 500 Hz。原始电压给定 600、持续 750 ms 的脉冲峰值 6 rpm、28 °C；应用至首份主控命令软件记录 1.964 ms，Router 接纳至连续三份反馈达到 2 rpm 为 9.551 ms，应用起点至同阈值为 12 ms。软件命令估计 119～238 µs、均值 162.8 µs（N=66），反馈 77～132 µs、均值 90.9 µs（N=133），最大 uncertainty 293 µs；样本包含脉冲结束后的零命令，不能外推为线级时延、动作延迟或最坏期限。
- 旋转中暂停主控 CPU 后，Router 累计 40 次 STOP 软件接纳，reset generation 1→2，两端自动以同一新会话 READY；主控 reset/ack 均为 2，旧给定未重放，最终 0 指令/0 rpm/在线。脚本 sleep 0.4 s 含探针开销，不当作实际停顿测量。注入期间主控 native RX HW lost=1；RouterLink dropped/gaps/overflow/invalid=0，两端 native Bus-Off=0。
- 最终 debug RAM 样本的 CAN1 TX 栈总量 4096 B，A5 未用前缀 Router 3044 B、主控 2724 B；两端 heap minimum=65368 B、current 分别 69592/73816 B。水位不是最坏栈证明。DM/LK、CAN4、物理断线/bus-off 和混合负载仍待板验，CPU 暂停恢复不代表完整故障验收；下述 v1 记录继续保留历史归属。

## Unreleased — 2026-12-01 启动映射与传输（v1 历史）

- 由真实远程 adapter 注册生成最多 64 条 manifest，启动描述覆盖 DJI、DM、LK 的反馈匹配、组帧槽、周期和事件；拒绝身份、组合槽和容量冲突。Router 启动时保留全部声明可导出的空闲 Classic 1M 总线，避免握手期间本地应用抢占；保留原物理编号及 remote CAN4。
- 新增 HELLO/CAPS、BEGIN/MAP/COMMIT/ACTIVATE/READY_ACK、整表 CRC 与幂等重试。配置在提交后冻结，业务只在 READY 后通过；心跳超时、重启、样本缺口/过期和溢出锁存故障。启动期 native 恢复后回收已取消控制帧的额度，READY 后不自动恢复业务。最终硬件提交与 READY 撤回互斥，故障清空未提交的软件队列。
- 数据使用 12 B 会话头、计数与逐样本标签/序号/毫秒年龄，最多四条 8 B CAN 载荷装入一包，每实体每包最多一次。64 条 FIFO 正常保留实际样本，8 条排队事件加一个在途事务使用确认/去重/重试；未映射的 DJI 组合槽必须为零。事件 ACK 仅代表 Router 软件队列接纳，CAN4 已开始的 SPI/硬件帧不能由清队列撤销。
- 复用原生 TX worker，FD RX 交给固定 16 包邮箱，硬件额度为 2；无新增线程/heap。专用链路不再分配普通 FD TX 存储，节省 5284 B 保守 heap 预算；remote 三槽缩减为 9360 B，本地 context 为 49152 B。新队列为普通 CPU BSS，DMA/BDMA/ITCM/heap 段规则不变。
- 主机 ASan/UBSan 验证本地三组差分、29 个 core 场景、协议双引擎丢包/重排/复位/超时、实际五类电机描述及 22 组运行时用例；184 项公共头独立编译通过。Minimal Debug/Release 与两个实际父工程使用同一 SDK 工作树编译通过。微秒聚合、速率准入、缺口后的连续位置恢复和 IMU/Input 桥接仍未实现；真实硬件验证结论见根变更记录。
- CAN1 1M/5M 双 H723 和 Router CAN2 的 GM6020 ID3 已验证自动映射、READY、约 1 kHz 反馈与 500 Hz 零指令，约 30 s 窗口无链路样本缺口/丢弃、溢出或 native Bus-Off。受控暂停主控后故障锁存，下游完成计数停止且不自动恢复；主控继续 tick 后反馈按超时 offline。未进行运动、DM/LK 真实事件、CAN4 或输入混合负载板测。

## Unreleased — 2026-12-01 逻辑通道与链路独占

- 增加 `Channel.h` 和 `RouterLink.h`：本地控制器仍为 1～4，`remote_can1～4` 使用独立逻辑编码并保留 Router 物理编号。MASTER/ROUTER 各自一次性声明 CAN1/2/3 专用链路；MASTER 另声明预期 Router 链路编号，CAN4 只作为下游资源。冲突检查覆盖先注册后声明、先声明后注册、公共 Classic/FD 发送和冻结；失败不抢占已有资源。
- Classic core 将逻辑通道映射到独立 context/backend，远程适配器沿用原 RX 分发、DM 编码和 DJI 组合帧路径；物理配置、原生 HAL、CAN4 worker 和 FD 原始 API 仍只接收本地物理编号。尚未接入握手、远程 worker 或转发协议；remote one-shot 未绑定 backend 时返回 NOT_READY，注册成功不表示 READY。
- 本地 64 adapter/64 route/64 one-shot/24 group 上限保持；三个远程 BSS 槽默认各 16 adapter/64 route/64 one-shot/4 group，adapter/group 上限可通过统一配置头覆盖。没有新增线程、优先级、IRQ、heap 分配或链接段规则；本地存储由 47936 B 变为 48048 B，ITCM 对齐后增加 128 B；远程存储数组为 15492 B，按实际镜像链接保留情况核对。
- 主机 ASan/UBSan 验证三个本地基线差分场景（四路 Classic RX/TX/组合帧/优先级/TTL、四路 FD、原本地容量）与 19 个新增场景（九种主控/Router 链路组合、三个 Router 选择、四类已有占用、非法编号、远程容量与组合槽边界）。真实 DM 适配器覆盖共享反馈 SID、通道隔离和 urgent 接纳后的清除。测试仅注入内部 backend，不代表真实转发已完成。
- ST Arm Clang 的 Minimal Debug/Release、两个原父工程的隔离副本及单独的 MASTER/ROUTER 注册配置编译链接通过；182 项公共头 C11/C++17 独立检查通过。启用三路远程注册的验证镜像 D1 使用 316992/327680 B；DMA/BDMA/Ethernet DMA/retained 区域保持，原生与 CAN4 硬件行为及混合负载待板验。本次不生成 HAL、不烧录、不接管调试器；原始产物和测试留在本地忽略目录。

## Unreleased — CAN 时间基准修复

- 2026-10-12：统一原生/外置 Classic/FD CAN 的回调、发送 TTL、适配器周期与重试到 `SRNOS_TimeMs()`，修复应用读取反馈年龄时混用 HAL 原点的问题；未绑定 backend 的截止点保持同域。公共函数签名和线程/内存布局不变。
- 增加 HAL 领先 12 ms 的回归、绑定前入队和回绕验证；Router/Native/External/FD/六种 Motors、公共头与 父项目 Debug/Release 构建通过。移除父项目补丁后板上 13/13 在线，年龄正常；CAN4/FD/物理断线本轮未板测。

## Unreleased

- 2026-11-11：Classic 帧/过滤器与 adapter 组帧拒绝非法 ID/flags/字段，不再静默截断；one-shot TTL 拒绝大于 INT32_MAX 的正值。Classic 上下文移除无效 0 号槽，默认 ITCM 占用从 59920 B 降为 47936 B；FD TX 存储仅按冻结的 FD 通道在启动时分配，按真实大小及每块 32 B 裕量纳入启动 heap 预算。每次分配前按同一门槛预检 heap_5 最大空闲块，容量不足先回收本次分配再返回失败，避免不可返回的 malloc-failed hook 抢先中止；保留 malloc 返回空指针的兜底，不发布不完整资源。路由、队列容量、调度及硬件协议不变；Minimal Debug/Release、示例/父项目、公共头编译与 map 核对通过（完整矩阵见根 CHANGELOG），不新增或运行主机测试，混合负载与分配失败行为待验证。

- 2026-10-06：CAN4合并为P1/4KiB单线程，4RX/4TX及半满8RX/1TX，32帧或1ms有界轮次；私有TX步进保留adapter游标/group/TTL，回调在该线程执行；CAN4停止逐唤醒读取CiINT，其旧派生调试字段与tx_complete_events保留但不累计，交付由端到端确认。FD原生采样点与MCP对齐，Classic时序不变。 联合验证结果与未验边界见 [CAN4 板测摘要](CHANGELOG.md#can4-20261006)。

- 2026-10-06：补充CAN1/CAN4 Classic/FD实测，3k双向尚未达标：Classic生产者错过周期，FD64B出现MCP RX FIFO溢出；8M默认时序首帧失败、测试专用80%仲裁采样点对照通过。生产实现未改。

- 2026-10-06：CAN1/3短接验证六模式和全部合法DLC/标准扩展ID，共356用例通过。Classic8B/FD8M64B各3k收发60秒分别CPU32.00%/35.13%，FD5M64B同档10秒通过；4M及以下64B同档过载，拒绝/TTL完全解释未交付。RX栈余最小3092 B、双IMU/INS连续1kHz；原Flash恢复，CAN2/4和物理故障恢复未测。

- 2026-10-03：四路独立启动冻结 Classic/FD 配置，默认 Classic 1 Mbit/s；新增 FD 原始订阅/one-shot/统计 API，精确支持 0..8/12/16/20/24/32/48/64 B，发送 BRS 固定、接收保留实际 EXT/BRS/ESI，禁止 ESI 发送和跨模式订阅/接收。现有 adapter 仍限定 Classic 1 Mbit/s；业务 FD 协议由父应用定义。
- 2026-10-03：FD 每路 32 订阅/64 TX 槽固定在 D1，四路默认 23312 B；Classic ITCM 队列不变。原生 80 MHz、每路固定 0x300 word Message RAM 窗口，FD 实占 676 word；MCP FD 16 RX＋12 TX/64 B 占 2016 B，Classic 配置保留。新增模式/速率/长度/错误主机回归与实际供应商寄存器 fake；PCB 离线，所有 FD 位时序/TDC、吞吐和混合负载待测。
- 2026-10-03：原生 RX 每轮仍最多 32 帧，改为每次搬运 4 帧，避免 4 KiB worker 栈被 64 B 帧批次挤满；不扩栈/heap。CAN4 拒绝冻结前初始化，配置和最终 OPMOD 有界确认，初始化失败不发布句柄；FD 最长 TTL 的毫秒到 tick 换算使用 64 位，保留永久等待。CAN4 完成事件只在确认 TXIF 后计数，纯 RX 共享 IRQ 不计；该计数不是逐帧交付量。针对性主机回归通过，硬件未测。

- 2026-10-03：按最新 P0/P1 要求：CAN1/2/3 保持 Realtime（48），CAN4 调至 High7（47）；IMU/INS 同属 P0，UART 服务同属 P1。MCP EXTI 改为 NVIC 6；通知、容量和收发状态机不变。

- 2026-10-03：按每路 3 kHz RX＋3 kHz TX 目标提高 CAN worker/IRQ 优先级；直接任务通知、冻结路由直读、惰性 group 暂存、批量 TX 唤醒、CAN4 重复 SPI 查询消减及 Release 热路径 -O2。原生满环改丢新 SPSC，真实 HAL Bus-Off 回调接入有界取消/退避/重入/隔离。新增真实驱动/worker 和四路虚拟负载主机回归；公共 API、八线程、栈/容量保持。验证范围为主机与固件构建，实际混合负载及物理故障恢复未验。

- 2026-09-29：59920 B Router 软件上下文改用 SRNOS_ITCM_BSS，启动配置前清零；原生 RX ring、DMA staging、队列和八个 worker 保持不变。路由/worker 主机回归、父项目与 Debug/Release 通过，板端预填后软件复位清零通过；当前 CAN1/CAN3 未短接，外部收发压力待验。

- 2026-09-28：INS 有效后完成 CAN1↔CAN3 1 Mbit/s、8 B 阶梯板测，累计交付 298342 帧；8000 帧/s 档 CPU 95.21%，10000 提交/s 档拒绝 15658 次，已接纳帧无损交付。恢复正常 Release；CAN2/CAN4 和故障恢复待测。

- 2026-09-28：CAN1/CAN3 外接回环发现 RX 硬件收到 2000 帧而 router 为 0。移除私有通知声明上的 weak，仅保留默认定义的 weak，确保 RX/TX router 强实现被链接；新增最终 ELF 检查，旧 ELF 明确失败、修复构建通过。未改变 HAL/IOC、线程优先级、容量或线格式。

- 修复 CAN4 事件等待中的临时 SPI 拒绝重试：查询/提交错误为未发送 one-shot 设置 1 ms 截止点，无需依赖可能不会出现的 TX IRQ；持续错误不延长原 TTL，空闲仍永久等待，实际 FIFO 满及 native 空位通知语义保留。实际 external backend/core 的无 IRQ 查询/提交失败、持续错误和回绕主机回归通过；板端待测。

- 2026-09-28：原生 CAN worker 私有文件改为 `native_can_rx.cpp`、`native_can_tx.cpp` 和 `native_can_backend_internal.h`，同步显式装配和主机测试；core/实际 RX worker 回归通过，调度和线协议不变。

- CAN 公共头移除启动/worker/ISR/冻结入口；GetStats 改为任务上下文输出副本。FDCAN/RS485/Indicators 自维护观测全局统一 SRNOS_ 命名。

- 保留八个 RX/TX worker；原生 RX 有界 32 帧并通知续跑、取消重复 clear，外置 drain 上限后真正 Yield。TX 空配置永久等待，one-shot 按过期点等待，adapter tick/urgent poll 保留 1 ms。主机 core 与真实 RX worker 回归通过，CAN 负载板测待验证。

- 2026-09-28：八个 RX/TX worker 改用统一框架及 SRNOS_CAN1..4_RX/TX 名称；原通知等待和排空批次保留。验证范围为主机与构建；本次未烧录，时序与开销仍待板测。

- 2026-09-28：板级配置与 router 私有状态解耦；Native 通过私有板级头取得 handle，MCP 默认绑定统一。路由语义不变，主机及固件构建验证通过，未板测。

## 历史验证补充

以下仅对应原测试固件与负载，当前配置和线程结构见 [README](README.md)。

主机路由/绑定测试及父项目构建通过；CAN1/CAN3 外接物理回环的历史结果与未验范围见下文。

2026-10-12 在 父项目发现并修复 HAL 与 RTOS 约 12 ms 原点差导致的反馈年龄回绕；主机覆盖启动/TTL/重试/超时/回绕，原生 Classic 13 个电机板测通过。CAN4/FD 本轮仅主机验证。

离线测试覆盖配置互斥、精确 DLC、64 B、模式过滤、错误/超时及实际驱动和 worker 路径；CAN4 寄存器 fake 使用未修改的供应商驱动。2026-10-06 CAN1/3短接已验证80MHz、Classic1M和FD1/2/4/5/8M真实收发；Classic8B、FD8M64B各3k收发60秒及FD5M64B同档10秒通过。该次仅测CAN1/3，CAN4共享SPI结果见本文后续实测边界；CAN2、总线故障与四路/UART混合负载仍待验证。必须按长度、BRS、仲裁/数据速率计算总线占用：64 B、4 Mbit/s 的数据字段在合计 6000 帧/s 时已占 76.8%，尚未计仲裁、CRC、帧间隔、位填充和重传，不能视为达标配置。

八个 RX/TX worker 改用统一框架及 SRNOS_CAN1..4_RX/TX 名称；RX/TX 保持分离。原生 RX 每轮最多处理 32 帧，满批次保留就绪事件并 Yield，空闲等待通知；不在自动清除的 Wait 后再次清除事件。外置 RX 保留 5 ms 硬件事件兜底检查，达到 32 帧批次上限主动续唤醒，并使用真正的 Yield。 栈、资源所有权和常驻线程数在该阶段保持。私有等待适配由 Kernel 驱动；普通等待不计入 step，处理期间 I/O/抢占/中断计入墙钟。统计不能替代板端时序验收。详见根文档及 Source/Kernel/README.md。

主机测试覆盖 TX 空闲/过期点/时钟回绕，以及真实原生 RX worker 的 70 帧突发分为 32/32/6、续唤醒和让出行为。CAN4 使用实际 TX backend 与 core，注入 SPI 查询/提交暂时失败且无后续 IRQ，核对重试成功、FIFO 满等待、持续错误 TTL 到期及空闲停止重试。线程栈和队列容量保留；负载与共享SPI已追加板测，见本文后续实测边界，总线故障恢复仍待验证。

2026-09-28 后续已完成 CAN1/CAN3 外接短测：完整 INS 负载下合计 8000 帧/s 全部交付、CPU 95.21%，10000 提交/s 出现队列背压；不代表业务安全预算或 CAN2/CAN4 验收。

与 Watch 共用 ITCM 后，当时默认 Release 尚余 2432 B，增大路由容量必须重新核对 map；超量会链接失败，不能静默回落到 D1。原生 RX 每次搬运 4 帧后，编译产物中回调前的静态调用链为 Debug 912 B / Release 896 B，较 32 帧局部数组节省 3016 B；这不包含应用回调、TLS 和异常上下文，2026-10-06六模式板测中CAN1/3 RX最小余量3092 B，只覆盖测试回调；父应用回调仍需自行验收。

目标为 CAN1–4 每路同时 3000 帧/s RX 与 3000 帧/s TX，四路共 24000 次收发/s。CAN1/3已按上述配置完成实测，四路同时运行仍待验收。Classic CAN 的收发共享物理总线，实际可用带宽还取决于 ID、DLC、位填充、仲裁及重传。adapter 周期单位仍为毫秒，3 kHz 指通道合计，不新增 333 µs 周期接口。

本轮主机测试覆盖四路虚拟 1 秒各 3000 RX＋3000 TX、满环/连续 IRQ/通知交错、CAN4 查询和重试、Bus-Off 回绕与有界恢复，并验证电机反馈快照并发。虚拟时间测试不测 MCU 吞吐。

FD 接入与资源合同见 [CAN README](README.md)，历史板测范围见下文。

## 优化前 CAN4 共享SPI实测基线（2026-10-06）

CAN1/CAN4短接：Classic单向3k完整交付，双向各2k整板CPU91.54%，请求各3k时生产者错过周期；FD5M/8M对齐配置64B各3k时MCP硬件RX溢出。默认8M仲裁采样点76.25%/80%不一致，测试将CAN1对齐80%后功能通过，但生产时序未改。双IMU/INS保持1kHz不代表CAN4吞吐达标。CAN2、四路/UART混合及物理故障恢复仍待验收。

<a id="can4-20261006"></a>

## 2026-10-06 CAN4 优化后验证

Classic 1M/8B 双向各 3k 完成 3×60 s＋600 s，零丢帧、拒绝、TTL 过期或硬件 RX 溢出；78 个十秒 CPU 窗口最高 53.9632%。双 IMU/INS 保持 1 kHz，含 6k 过载窗口的完成间隔、采集耗时、SPI 排队峰值分别为 1143/151/112 µs。FD 五速率的 320 个格式用例及过载恢复通过，64 B 双向各 3k 在 5/8 Mbit/s 下 CPU 约 61%。实测仅 CAN1/CAN4 短接，CAN2/3/UART 同时满载及物理故障尚未覆盖；结束时恢复原 Flash 并释放探针。
