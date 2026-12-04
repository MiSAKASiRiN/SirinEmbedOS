# Changelog

## Unreleased — ECM/TCP（2026-12-05）

- 增加可选 ECM backend、DHCP 单主机固定租期、mDNS 和两个 TCP stream 槽。应用仅使用无 lwIP 类型的公共接口。
- 复用 worker 已有快照工作区完成链路队列清理，避免 1.5 KiB 临时变量扩张整个 lwIP 调用栈。
- 默认关闭，扩展 lwIP heap 32 KiB；worker 仍为优先级 15/6 KiB/5 ms。父应用负责最终 D1/RTOS 预算。
- 主机使用仓库内 lwIP 验证 DHCP Discover/Offer/Request/ACK、含项目 TXT 的 mDNS 公告、TCP 环形队列跨界收发和断链令牌失效。诊断父项目 Debug/Release 构建通过，实机直连待复测。

## Unreleased — NTP

- 2026-10-21：新增启动冻结的单服务器 SNTPv4 客户端与 NetworkStatus.ntp；复用 Network worker 和 lwIP，独立临时端口，不占用应用 UDP 槽。Clock 提供启动时间/可选绝对时间。
- 完成源/模式/版本/originate/同步状态/时间窗口检查、四时间点补偿、退避、KoD、断链失效、单次及周期校时。覆盖 2036 era，保留原有调度和超时时基。
- 实际 lwIP 主机测试通过；未修改第三方或生成区、未烧录，Jetson chrony 互通和软件时间戳精度待板测。

## Unreleased — 输入与消息

- 2026-10-21：增加专用 Message UDP 端口，与四个 raw 端口并存；直接分发并隔离 raw 接收 API，使用真实 lwIP 主机测试覆盖第五端口。

## Unreleased

- 2026-11-11：以一个启动绑定并冻结的私有 datagram 回调替代对 Message 的反向依赖；固定第五 PCB、原始 UDP 接口、来源检查和丢弃统计保持。服务预算复用线程栈常量，启用仍预留 7 KiB。静态复核及固件编译结果见根 CHANGELOG；未运行主机测试或板端网络验证。

- 2026-10-17：增加按端口启动冻结的纯接收选择器，提供拒绝、保留首包、最新值替换和幂等事件锁存；默认行为不变。锁存事件覆盖待收值，阻止普通包覆盖，并跨排队期限和 link epoch 保持至消费；SDK 不识别业务协议。
- 原单槽及独立锁存标记由同一临界区读写，回调在临界区外执行；新增一个共享静态报文快照，不新增任务或每端口报文槽。配置及状态结构扩展，追加替换/锁存计数，需整体重编译。
- 新增真实 lwIP 主机回归及父项目 STOP→底盘任务→CAN 软件集成回归；PCB 离线，本次不构成物理网络或电机停机时延验证。

- 2026-10-14：接入固定 lwIP 2.2.1，静态 IPv4 默认 192.168.1.50/24；初始化可覆盖，只有 IPv4/ARP/UDP/ICMP 被编译和接收。提供冻结 UDP 端口、非阻塞复制 API、统计和低优先级 worker。
- 有限静态内存、显式 5 ms 等待、ARP 前发送期限、链路 epoch 清队列/交付检查；保留 raw Ethernet 独立模式，网络开启后拒绝应用争用。
- 主机真实协议栈 ASan/UBSan、SDK 编译/命名/边界验证与父项目无电机板测。首次板测发现 loop period 仅为统计导致缺少等待，已补显式等待及回归；原始板测记录由父项目保管。
