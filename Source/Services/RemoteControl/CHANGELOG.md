# Changelog

## Unreleased — 2026-12-30

- RouterLink 按实际大小传递 39/69 B 的 0311 帧，主控校验长度及双 CRC 后分发。主控和路由角色编译通过，未做双板吞吐实测。

## Unreleased — 2026-12-13

- 按 RouterLink 角色分离 VT03 桥接收发，OFF 排除桥接状态。12 项主机检查通过，未接入真实接收机复测。

## Unreleased — 2026-12-05

- 支持主控接收远程 VT03 遥控与图传消息，按链路会话和源时间处理失效。

## Unreleased — 2026-12-02 设备确认会话校验

- VT RouterLink 消费者调用设备复位确认时同时传入事件 session，适配四参数公开 API；保留只确认设备、不同步失效 VT/Input 的行为。全链复位仍清输入及旧包，独立回归与固件验证见 CAN 模块本轮记录。

## Unreleased — 2026-12-02 设备隔离

- VT RouterLink 消费者确认独立设备复位事件但不清 VT/Input/Message，保留全链会话复位的原清理；协议整体升级 v5，原 received_ms 时间修复保持。板端与集成验证随 CAN 隔离记录。

## Unreleased — 2026-12-02 远程包接收时间

- RC 与 A5/0311 消费改用 RouterLink 读取上下文的 `received_ms`，避免 InputIO 周期起点早于 PacketRead 时钟时，减去较新的年龄产生伪时间回退、额外 Input epoch 或错误 Message 时间。保留原运输年龄、过期检查、逐帧边沿和相对增量；不刷新包的有效期，不改变公共 API、线协议、线程或栈配置。
- 实际源码通过严格告警及 ASan/UBSan 的 15 个集成场景，包含同周期两包、32 位时钟回绕及 0311 时间；对照旧消费逻辑时，两次发布可使时间回退 2 ms 并额外增加两次 epoch，修复后保持原时间和 epoch。原有逐帧边沿、相对量、复位、代次切换、UART 故障与背压场景保持通过；16 个 RouterLink Packet 场景及直接 PacketRead 过期检查通过。ST Arm Clang 完成受影响 RouterLink/VT03 实现编译；完整固件与板端表现待集成实测，此问题不能解释物理 UART RX 停流。

## Unreleased — 2026-12-01 VT03/VT13 双向 FDCAN 转发

- 启动配置增加主控远程端口请求与 Router 导出声明；本地绑定、远程接收和导出三种模式互斥，并检查 CAN RouterLink 角色、双向 UART 能力和资源冲突。Router 在启动期预留一份串口资源，首次映射后选择并固定物理 UART，重连复用该端口。
- InputIO 复用 VT03 解码、Input、Message 与 VideoLink：每份有效 21 字节 RC 分别发布，保留按键边沿与相对增量；39 字节 0x0311 转发保持 VIDEO 来源和接收年龄，反向 0x0310 保持完整 309 字节与原有 40 Hz 限制。CAN worker 只处理有界传输队列，不执行输入回调或串口阻塞操作。
- 串口错误、恢复和溢出在读取前后复核；即使 UART 尚未恢复，也通过存活的板间链路发送有序失效标记，先清远程 Input、SirinRMT、VIDEO 来源队列和待发送应答，再接收新状态。链路重置先清状态，Router 还须等串口已接受的 TX 完成或取消后再确认；保留 SirinRMT 去重状态，避免跨会话重放旧使能与缓存应答。
- 12 组 ASan/UBSan 主机集成回归通过，使用实际 InputIO、VT03 RouterLink、Framer、Input、SirinRMT、Message、VideoLink 和协议编解码，仅替代 RTOS、Serial 与 CAN packet 边缘。覆盖配置互斥、延后选口、本地等价用法、逐帧边沿/增量、双向完整帧、复制所有权、背压、CRC/嵌套 A9、分片超时、读取中途串口错误、断线立即失效、混合来源队列清理、接收年龄、读取边界 generation 变化、取消后等待 TX 清空及不重放。
- ARM 构建的静态栈记录中，VT03RouterLinkStep（含内联串口轮询）为 936 字节；Router 反向入串口的已知调用链约 1840 字节，主控内置 SirinRMT 解码链约 1664 字节，继续使用原 InputIO 3072 字节栈。以上不含全部小型被调函数和异常现场；自定义 Message 回调若同步调用 MessageSend VIDEO，基础调用链约 2304 字节，须另计业务回调栈。实际栈高水位仍以板端测量为准。
- 双板修正启动屏障后，首次启动至排空的 RC 逐帧 Input 事件、按键边沿/相对总量、0311 Message 和反向 Packet/UART TC 完整对账通过；与电机零指令、反馈和 INS 并行的稳定窗口没有新增内容或传输错误。暂停 Router 使 Input/业务门控失效、队列清空，重连后新 epoch 恢复；UART9 冻结后拒绝运行中的新 UART8 请求，重启后同一 Router 固件首次选择 UART8 并恢复业务。实测 InputIO/Serial 栈余量、heap、包数、软件年龄、故障期拒收及夹具观察边界见[根 CHANGELOG 的 VT03/VT13 记录](../../../CHANGELOG.md)。VT03/VT13 实体仍未接线，RX 由软件注入；仅验证真实 FDCAN 双向链路、SDK 接口与 UART DMA/TC，不包含物理 UART RX、外部接收或设备兼容性验收。

## Unreleased — 2026-11-11 配置与资源合同

- DR16/VT03/W.Bus/VT02 的串口格式校验供系统配置和 Init 共用，保留 DR16/VT03 公开 CheckSerialConfig 返回约定；W.Bus 非 DUPLEX 配置在系统预检阶段拒绝。InputIO 创建与 4 KiB 启动预留共用栈常量。
- 协议载荷、反相选择、线程优先级和相对等待周期保持；本轮验证限定为编译，未新增或运行主机测试，未进行板端验证。

## Unreleased — VT02 SirinRMT 串口恢复

- 旧图传 InputIO 在 VT02 串口流重置时同时使显式注册的 SirinRMT 来源失效；保留键鼠与自定义数据的独立路由、接收任务和串口所有权。ASan/UBSan 主机集成覆盖溢出、重复包和恢复后的新数据，未进行板端测试。

## Unreleased — VT02/VT12 接入整理（2026-11-04）

- 明确 MCU 侧 RX/TX 方向、冻结配置和独占约束；新增完整用法指南与可编译公共示例，保留已验证的 wire 行为和 InputIO 资源。具体现场与硬件改动前的恢复材料保存在父项目。

## Unreleased - VT02显式TX（2026-11-03）

- 内置VT02来源提供Send/Flush，受既有Serial的tx_enabled限制；保持单一所有者和InputIO接收循环，不增加任务/自动发送。SDK主机集成和父项目Debug/C11/C++17公共头验证通过；当前VT02/VT12的0302/0309/0310三包30字节上行由NS核对成功，兼容性不泛化到其他固件或长度。

## Unreleased - VT02/VT12（2026-11-01）

- 按官方 2024 V1.6.4 增加 115200/8N1 的旧图传 A5 RX；0304 发布独立键鼠 Input，0302 原样送独立 VT02 Message transport。与裁判常规链路、VT03/13 互不混用。
- 新增 vt02_port、公有解码/绑定接口、串口格式/冲突检查与 InputIO 堆预算；新增静态缓冲，沿用原任务、优先级与栈，SDK/父项目需整体重编译。无旧图传 TX 或运动映射。
- ASan/UBSan 主机验证覆盖官方 CRC 表生成的固定向量、所有分片边界、粘包、符号极值、CRC/错误长度/未知命令/嵌套载荷、随机流、实际 InputIO/Input/Message 分发、按键边沿、独立时效、UART 异常/恢复、时钟回绕及有界轮询；父项目 Debug/Release 编译通过。未烧录，未进行真实图传或板端时序验证。


## Unreleased — W.Bus 丢帧处理

- 2026-10-21：修正单次接收机 frame_lost 导致 Input epoch 变化、父项目使能锁定的问题。仅 LOST 时跳过发布，不刷新任意有效字段或时间；FAILSAFE（含 LOST+FAILSAFE）立即失效，UART 溢出/错误/流重置仍撤权。独立解码器、公共 API、串口、任务和内存布局不变。
- SDK 实帧回归覆盖启动 LOST、有效帧后 LOST、同批混合、持续 LOST 过期、FAILSAFE 优先/同批恢复和串口异常；父项目回归验证短缺帧保持、有效字段 50 ms 边界/超过后停机、恢复不自动使能。板端结果由父项目验证记录维护。

## Unreleased — 输入与消息

- 2026-10-21：保留物理解码器并逐帧发布独立 Input 来源；添加 W.Bus 内置绑定及 Serial 丢帧恢复；删除 RC 全局仲裁、post_map_hook 与固定通道 API。修复 DR16 批次满帧后丢弃剩余字节的问题。

## 2026-10-20

- 新增独立 [W.BUS 接收模块](WBus/README.md)，通过公共 Serial 接口绑定/轮询，保留原始值和失控标志，不改动既有遥控仲裁。

- VT03 所有者支持可选 A5/遥控混合解析，`SRNOS_VT03Config`、Framer 及启动配置扩展，需整体重编译。Framer Init 清空回调；已识别 A5 的载荷不再被误识别为遥控帧，CRC16 失败整包丢弃，未完整包有 10 ms 超时。
- 原 RC 线程同时驱动 VideoLink 非阻塞发送；任务、优先级和栈预算不变。主机验证覆盖每个分片边界、载荷嵌入遥控帧、CRC 错误与恢复。

## Unreleased

- 2026-10-03：SRNOS_RC 纳入 UART P1，统一 High7（47）；执行周期、协议、栈和线程数不变。随 Serial 主机回归及父项目/Debug/Release 构建验证，板端时延待验。

- 2026-09-28：DR16、VT03 与仲裁接口统一使用 `SRNOS_*`，公开头位于 `Services/RemoteControl/`，不依赖 HAL/CMSIS/FreeRTOS。设备协议值和映射不变，Serial 通道由启动配置冻结，父项目只通过公开状态和仲裁 API 使用输入。验证范围为主机与构建；未重新烧录。

- 2026-09-28：SRNOS_RC 接入托管单轮与相对 1 ms 等待，解码与仲裁行为保留。验证范围为主机与构建；本次未烧录，时序与开销仍待板测。
