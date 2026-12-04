# USB 主机接入

USB 模式在启动时选定。CDC1 与 ECM 共用 SirinLink V2 的路由、参数存储、订阅、采样编码和命令处理。父项目登记一份参数与遥测目录，记录日志时调用 `SRNOS_LogPrintf()` 或分级宏。

| 内容 | 双 CDC | ECM |
|---|---|---|
| 握手、参数读写和保存加载、命令、订阅与取消、应答、普通事件、可选诊断 | CDC1 | 协议 TCP |
| SOURCE V1/V2 和专用二进制流的实时样本 | CDC1 | 单播 UDP |
| 已缓存的启动文本，随后为实时日志 | CDC0 | 归属同一会话的独立日志 TCP |

## 父项目配置

默认双 CDC 使用 SDK 的默认配置。ECM 需在父项目通过 `SIRINEMBEDOS_CONFIG_HEADER` 指定的配置头启用 `SRNOS_NETWORK_EXTENDED_ENABLE=1`。应用源文件包含 `SirinEmbedOS/Kernel/System.h` 与 `SirinEmbedOS/Services/Logging/Log.h`。以下 C 片段放入 `SRNOS_ApplicationConfigure()`，以一个可用的 UDP 槽为例。身份字段使用父项目获配的 VID、PID 及产品字符串，所有端口均可由父项目选择。

```c
config->usb_enabled = true;
config->usb_ecm_enabled = true;
config->usb_ecm_identity = (SRNOS_USBECMIdentity){
    PROJECT_USB_VID, PROJECT_USB_PID, 0x0100, "Example", "Controller"
};
config->sirin_link_enabled = true;
config->logging_enabled = true;
config->log_backends |= SRNOS_LOG_BACKEND_USB_CDC;
config->network.enabled = true;
config->network.usb_ecm = true;
config->network.tcp_port = 12000;
config->network.sirin_link_udp_port = 12002;
config->network.udp_ports[0] = 12002;
config->network.udp_port_count = 1;
config->network.log_tcp_port = 12001;
```

例中主控使用 SDK 默认静态地址 `192.168.1.50/24`，主机给 USB 网卡设置同子网的另一地址。需要自动分配地址时可配置直连 DHCP。使用已有 UDP 监听的项目应追加一个空槽，并将其选择器置为 NULL。共享模式由 HostComm 独占协议 TCP、日志 TCP 和该 UDP 端口。其他 UDP 端口保持原有用途。仅使用通用 ECM 网络时，关闭 SirinLink、清除 USB 日志后端位，将两个新增端口置零。仅关闭网络日志时，清除 USB 日志后端位并将 `log_tcp_port` 置零。[网络配置](../Source/Services/Network/README.md)

网络扩展将 lwIP heap 从 8 KiB 增至 32 KiB。共享模式复用两个 4 KiB RX / 4 KiB TX 的 TCP 槽，HostComm 栈从 3 KiB 增至 5 KiB。先核对最终 ELF/map 的 D1，再核对 `SRNOS_SystemHeapBudget()` 与线程实际余量。例如，带共享服务的小型父项目可配置 D1 heap 92 KiB、DTCM heap 76 KiB、应用对象池 16 KiB。这是一组可链接的实例，实际父项目须按其任务重新预算。

## ECM 会话的字节格式

以下整数均为小端，魔数为 4 个 ASCII 字节，无末尾 NUL。主机只需要预先知道设备 IP 和协议 TCP 端口。一个协议客户端可以同时持有日志和遥测连接。日志模式只需执行第 1、4 步。

1. **建立主会话。** 主机在协议 TCP 发送 `SLK1`。设备返回 36 字节，依次为 `SLK1`、16 字节随机令牌、启动 ID（u64）、连接代次（u32）、本机遥测 UDP 端口（u16）、日志 TCP 端口（u16，零表示关闭）。启动 ID 与连接代次拼成 12 字节会话标识。握手允许 TCP 分片，前导错误或 3 秒内未完成时设备关闭连接。协议监听槽已占用时拒绝第二个连接。
2. **执行协议操作。** 在同一 TCP 流连续发送完整的 SirinLink V2 帧，保留 CDC1 的 COBS、CRC32、序号和状态码。SYSTEM/HELLO 查询基本协议能力，可通过 `0x30/0x01` 查询诊断扩展。参数查询、读写、保存、加载和普通事件都通过此流。延后命令的 ACCEPTED 与最终结果使用相同请求序号。超时后盲目提交新序号可能重复执行业务。[V2 线协议](SirinLink.md)
3. **绑定并接收遥测。** 从固定 UDP socket 向公布端口发送 `SUB1` + 令牌。设备只向协议对端 IP 的该源端口回复 `SUA1` + 会话标识。同一端点可重试。收到回复后，通过协议 TCP 订阅；提前订阅返回 BUSY，绑定后使用新请求序号。每个样本数据报为 `SUT1` + 会话标识 + 数据报序号（u32）+ 一帧完整 V2 样本（含首尾零）。服务 4 的 EVENT 消息 0x02、0x07、0x12 分别承载专用流、SOURCE V1、SOURCE V2。主机校验发送端、会话、长度、CRC 和序号，按 u32 回绕处理重复及乱序。数据报序号标记发送尝试；FIFO 成功回调表示本地网络队列已接纳，实际送达率需在主机测量。
4. **打开日志。** 向公布的日志 TCP 端口发送 `SLG1` + 令牌。验证成功后，设备先发送最多 2048 字节的已缓存启动文本，再发送新日志。TCP 字节流中没有额外行头，主机按文本换行解析。日志可单独关闭和重开，每次重新绑定都从启动缓存开头回放。慢读时按整条丢弃当前无法入队的实时日志，协议 TCP 和 UDP 使用各自的缓冲。

主会话断开或 USB 网络链路重置会撤销令牌、日志归属、UDP 端点、订阅和来源状态监视。新连接重新握手、绑定和订阅，主机按会话标识丢弃在途旧包。已开始执行的命令可能已有业务副作用，旧完成结果不会投递给新会话。令牌用于可信 USB 直连设备上的连接关联，在链路上以明文传输。

## 主机工具与迁移

在 SDK 根目录执行。每条命令独占一场会话；同一应用要同时读日志和调参时使用一个 `Session`，分别读取两个 socket。[Python 客户端](../Tools/SirinLink/README.md)

```sh
python3 -m Tools.SirinLink.ecm 192.168.1.50 12000 hello
python3 -m Tools.SirinLink.ecm 192.168.1.50 12000 sample --index 0 --hz 10
python3 -m Tools.SirinLink.ecm 192.168.1.50 12000 log
```

以前通过 `SRNOS_SirinLinkSubmitLog()` 输出已排版字节的调用者改用 `SRNOS_LOGI_SRC("App", "gain=%u", gain)` 或 `SRNOS_LogPrintf(SRNOS_LOG_INFO, "App", "%s", message)`，由 Logging 统一加入时间、级别、来源与行尾。原 SirinDiag 父项目改用启动期的 `SRNOS_DiagRegister()` 提供可选元信息。主机客户端按上述协议连接。[诊断扩展](../Source/Services/SirinDiag/README.md)
