# Changelog

## Unreleased — 2026-12-23

- 统一接收分发、消息类型和超时规则，增加 `SRNOS_RefereeRead…`、`SRNOS_RefereeMessageValid` 与 `SRNOS::Referee`。功率组合一次读取最新的限制、缓冲与供电位。保留 `SRNOS_RefereeGetSnapshot`，移除 `SRNOS_DebugRefereeSnapshotRawDbg` 及每帧 464 B 镜像复制。原调试观察项可改用 `SRNOS_RefereeGetDebugWatch` 查看摘要，完整字段通过全量接口读取。
- 单核任务临界区内同时发布状态和事件，去掉每槽的写入标记。默认 64 槽从 1536 B 减至 1280 B，保留每读者游标和覆盖计数。接收任务只提取调试字段，栈配置与调度不变。
- 独立 C11/C++17 头文件和示例、Minimal Debug、父工程多配置构建通过。主机回放覆盖 24 类消息、分片、CRC 与长度错误、时效、八种供电位组合、并发读、事件覆盖及独立游标，ASan 和 UBSan 通过。Sentry 实板 UART9 收到连续的 0x0206 帧，读者游标跨过 64 槽后无丢失。未测临界区耗时与调度抖动。

## Unreleased — 2026-12-20

- 新增可选 D1 静态线程与串口资源，修正供电状态对单比特字段的重复掩码。Debug 和 Release 固件离线回放通过分片、连续帧、CRC 拒绝、超时和八种供电位组合检查。实板服务启动，未收到实际裁判帧，发送与 UI 未验证。

## Unreleased — 2026-11-11 配置与资源合同

- 系统预检和 RefereeBindChannel 共用 115200/8N1、RX/TX 校验，直接绑定入口也拒绝不满足现有内置通道合同的配置。worker 创建与 4 KiB 启动预留共用栈常量，线程数和优先级保持。
- 本轮验证限定为编译，未新增或运行主机测试，未进行真实裁判链路验证。

## 2026-10-25

- 删除从未参与发送的旧 TX 状态及仅清零这些状态的 `SRNOS_RefereeTxInit()`。旧应用移除该调用；SDK 按启动配置绑定 Serial，现有发送 API、协议和线程保持不变。

## Unreleased

- 2026-10-03：SRNOS_Referee 纳入 UART P1，统一 High7（47）；执行周期、协议、栈和线程数不变。随 Serial 主机回归及父项目/Debug/Release 构建验证，板端时延待验。

- 2026-09-28：全面迁为 SRNOS_Referee 命名和纯 SDK 类型，TX 超时明确为毫秒；删除空 TX Task，UI 结构保留 wire 尺寸。公共头/父项目构建验证，板端裁判链路待测。

- 2026-09-28：SRNOS_Referee 接入托管单轮与原相对延时；初始化失败返回统一出口，无独立发送线程。验证范围为主机与构建；本次未烧录，时序与开销仍待板测。
