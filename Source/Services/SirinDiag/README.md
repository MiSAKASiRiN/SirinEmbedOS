# SirinDiag 数值诊断协议

父项目可通过 [SirinDiag.h](../../../Include/SirinEmbedOS/Services/SirinDiag.h) 提供只读的 profile 1 数值诊断服务。SDK 处理 SirinLink V2 封帧、TCP 单会话与请求重放、描述符分页和校验、状态查询与监视、UDP 探测绑定，以及 SOURCE 订阅与数值发送。网络端点只分发这里实现的消息。当前支持 Device、Source、Signal 三种描述对象及 float32、int32、uint32、bool 样本。

## 父项目接入

1. 在父项目的 SDK 配置头设置 `SRNOS_NETWORK_EXTENDED_ENABLE=1`。在 `SRNOS_ApplicationConfigure` 中启用 USB 和 ECM，通过 `usb_ecm_identity` 填写项目的 VID、PID、BCD 设备版本、厂商和产品名称。选择 `network.usb_ecm`，配置 IPv4、TCP 监听和一个应用 UDP 端口。需要自动发现时，由项目发布 `_sirindiag._tcp`，其中服务字段为 `_sirindiag`，TXT 公布的设备和产品 ID 应与 DeviceDescriptor 一致。详见 [USB](../USB/README.md) 和 [Network](../Network/README.md)。
2. 父项目持有 `SRNOS_DiagConfig`、来源 ID、信号表及字符串。它们在运行期保持有效且只读。来源 ID 和信号对象 ID 分别严格递增且非零，可以不连续。信号在数组中的位置是本版目录的 SOURCE index。父项目按 SOURCE V2 规则提供目录 hash，并为描述变化分配新的 descriptor revision。
3. 网络配置冻结后，在同一个周期任务初次运行时调用 `SRNOS_DiagInitialize(&config)` 并检查返回值，之后每轮调用 `SRNOS_DiagStep()`。推荐 5 ms 周期。此任务独占该 TCP 监听器的连接槽和诊断 UDP 端口。回调仅在该任务中执行，应读取有界快照。
4. `describe` 按 kind 和对象 ID 输出稳定的 UTF-8 JSON，返回实际字节数。DeviceDescriptor、来源、信号、能力以及可选模型引用均由父项目定义。`sample` 返回对应 index 的值、采样序号、采样时刻及有效位。`status` 提供各来源的健康和计数字段。SDK 编码状态记录并独立生成 source 0 的会话状态。

单个描述对象最多 2048 字节。SDK 最多索引 32 个来源和 32 个数值信号，同时订阅最多 8 个，订阅总频率上限为 400 Hz，步进 5 Hz。最多监视 3 项状态（含会话状态），周期为 1000 至 10000 ms。项目在描述符中公布与自身目录和实现一致的能力；raw、解码模式切换等能力应声明为关闭。UDP 绑定到当前 TCP 对端、令牌、会话和代次，更换对端端口需重建会话。

服务使用静态重放、编帧和描述符工作区。扩展模式的 lwIP heap 为 32 KiB。父项目应结合最终链接 map、RTOS heap 和诊断任务栈确定资源预算。
