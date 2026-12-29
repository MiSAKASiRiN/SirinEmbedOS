# 遥控输入

RouterLink 的 ROUTER 构建可设置 `remote.vt03_export_enabled` 导出一个空闲 UART。MASTER 构建可接收远程 VT03，OFF 构建仅支持本地端口。主控通过 vt03_router_port 声明该端口，InputIO 逐帧发布遥控输入并分发 VIDEO 消息。 [主控接入](../../../Docs/FDCANRouter.md)

接入 VT03/VT13、DR16、W.Bus 或 VT02/VT12 时，分别设置 `remote.vt03_port`、`remote.dr16_port`、`remote.wbus_port` 或 `remote.vt02_port`。启用的协议在启动时绑定 Serial 并自动注册独立 Input 来源。运行期通过 [Input](../Input/README.md) 的快照/事件接口读取。SDK 不选择活动遥控器，不配置优先级、死区、底盘方向或控制模式。

## VT03/VT13 接入

UART9 接 VT03 时，使用 921600、8N1、普通双线 UART 模式。将 VT03 TX 接到 MCU RX 并共地，在配置回调中声明该串口并设置 `remote.vt03_port`；仅接收遥控时可关闭 TX。完整的只接收配置见 [UART9 接线示例](../../../Examples/PrototypeBindings/bindings.c)，与 CAN 电机和其他协议共存的配置见 [初始化配置](../../../Docs/Config.md)。

在应用任务中可用下面的 C 函数读取第一个摇杆轴。返回成功时，输出范围为 −10000～10000，对应 −100%～100%；失联或字段过期时由调用者处理。

```c
#include <SirinEmbedOS/Services/Input.h>

bool AppReadVt03Axis(int16_t *axis)
{
    SRNOS_InputSnapshot sample;
    SRNOS_InputSource source = SRNOS_InputFind("vt03");
    if (axis == NULL || source == SRNOS_INPUT_INVALID_SOURCE ||
        SRNOS_InputReadSnapshot(source, &sample) != SRNOS_INPUT_OK ||
        !sample.online || (sample.normalized_valid & 1u) == 0u) {
        return false;
    }
    *axis = sample.normalized[0];
    return true;
}
```

档位读取 `raw[5]` 前检查 `channels_valid` 的位 5；键盘、鼠标和扳机检查相应的 `buttons_valid`。需要逐次消费按键边沿或鼠标增量时，用本消费者自己的游标调用 `SRNOS_InputReadEvent()`。[Input 读取合同](../Input/README.md)

需要图传业务数据时，增加 MCU TX → VT03 RX 接线，打开同一端口的 TX 并设置 `remote.video_link_enabled = true`。SDK 在同一 RX 所有者中区分遥控帧和 A5/0311，后者独立分发；遥控在线状态只由物理遥控输入更新。[VideoLink](../VideoLink/README.md)

## 经 Router 使用 VT03/VT13

本地接入继续使用 `vt03_port`。远程接入在主控启动配置中使用 `vt03_router_port`，其值就是 Router 的物理 UART 公共枚举。Router 固定固件只开启导出，不固化接收器接在哪个端口。以下为需集成到各板 `SRNOS_ApplicationConfigure()` 的片段，先声明对应的 CAN RouterLink 角色和 FD+BRS 控制器：

```c
/* Router: one deferred VT03/VT13 endpoint. */
config->remote.vt03_export_enabled = true;
config->remote.video_link_enabled = true;
/* Do not also assign vt03_port or add this UART to config->serial. */

/* Master: request Router UART9, instead of a local vt03_port. */
config->remote.vt03_router_port = SRNOS_SERIAL_UART9;
config->remote.video_link_enabled = true;
config->remote.sirinrmt_transports |= SRNOS_MESSAGE_VIDEO; /* Optional SRMT input. */
```

Router 在调度前预留一个 Serial 端点的同步对象、队列和候选端口所有权；候选为未分配给本地用途的 USART1、USART6、UART8、UART9。首次完整映射提交后，按 VT03 类型的固定 921600/8N1、不反相、RX/TX DUPLEX 配置启动选中的端口，不增加运行期分配；UART7 固定 RS485，不能用于本桥。选口属于首次启动映射安装，之后不可修改，重连逐字节复用已冻结的注册表。基础 CubeMX 初始化不表示已经启动 VT03 收发。

本地、远程代理、Router 导出三个模式互斥；本轮远程模式必须同时启用 `video_link_enabled`。Router 导出模式不注册本地 `vt03` 或 `sirinrmt.video`，也不运行本地 VideoLink 自动应答。主控保留 `InputFind("vt03")`、Input 快照/事件、Message 的 VIDEO/endpoint=0、`VideoLinkSend()` 和遥测注册接口；上述摇杆读取代码无需更换。需要 SirinRMT 的 VIDEO 输入时由主控显式打开对应位，其他传输来源保持独立。

Router→主控逐份转发 CRC 有效的原始 21 B 遥控帧和完整 A5/0311（39 或 69 B）；反向转发 A5/0310（309 B）。不把多个 RC 帧合并成 latest 状态，因此正常负载下保留按键边沿与鼠标相对增量。桥接在两端各占用一项 RouterLink 复位消费者，与应用共用八项上限。完整包在 InputIO 消费，CAN worker 只做有界搬运；现有 3072 B InputIO 栈、优先级 47 和 1 ms 调度方式保持。VideoLink 的所有发送继续共用 50 Hz 上限，成功表示复制到本地发送队列，不代表 UART TC、图传交付或接收机执行。

RouterLink 复位时，InputIO 在自己的周期使 `vt03` 与 `sirinrmt.video` 失效，清理旧 VIDEO 消息队列及服务 ACK，完成清理后确认 generation；SirinRMT 会话/序号去重状态保留。Router 取消旧 UART 发送并等已接纳项结束/取消后确认，已经在线上的字节不能撤销。UART 错误、溢出或恢复会清除半帧并通过有序失效标记通知主控；收到传输序号缺口也先失效再应用当前新包。不自动恢复应用使能或控制状态。

完整包传输年龄达到 50 ms 会丢弃；主控还按 `offline_ms` 检查，并用 RouterLink 读取上下文的本地 `received_ms` 估计发布 RC 与 0311 数据。该时间与传输年龄由同一次时钟取样形成，不使用 InputIO 周期起点重新减去年龄，也不在消费时刷新有效期。年龄包含两端软件排队，不含全部仲裁/硬件传输时间。半包、重复或错误不会部分发布，相对量不会靠重传重复执行；这不是必达消息总线。没有 VT03 实体时，RouterLink 可以 READY，但 Input 保持 offline。

通过公开 `Services/RemoteControl/VT03/RouterLink.h` 的 `SRNOS_VT03GetRouterLinkStatus()` 查询模式、候选位图、选定口、UART/桥接计数；`CANRouterLinkGetPacketStatus()` 查询分片队列，`SerialGetPortStats()` 查询 Router 实际 DMA/TC 计数。Router 的 bridge ready 还要求 UART hardware_ready；主控的 ready 仅为传输门控，不能证明接收器健康。[完整 FDCAN 合同](../../../Docs/FDCANRouter.md)

## 各协议的输入布局

系统配置预检与各协议 Init 共用串口格式校验。W.Bus、VT02 只接受普通 DUPLEX 通道，固定 RS485 的 UART7 不适用；反相要求仍按各协议和实际接线配置。InputIO 的栈常量与启动预算一起维护，启用物理接收器、远程 VT03 桥或消息 UART 时保守计入 4 KiB，不改变线程优先级或轮询周期。

| 来源名 | 接收 | 通道布局（零起始） | 按键/增量 |
|---|---|---|---|
| vt03 | VT03/VT13，21 B 遥控帧，921600/8N1 | 0…3 摇杆，4 拨轮，5 档位（0/1/2 原值） | 键盘位 0…15，鼠标位 16…18，Pause/Fn1/Fn2/Trigger 位 19…22，相对 xyz。 |
| dr16 | 18 B DBUS，100000/8E2 | 0…3 摇杆，4 AUX 原始值，5/6 为 s1/s2 的原生 1上/3中/2下 | 16 位键盘，其中既有 DR16 低八位 W/S/A/D/Q/E/Shift/Ctrl 转为 Input 的低八位；高八位原位保留。鼠标 L/R 位16/17，相对 xyz。 |
| vt02 | [VT02/VT12](VT02/README.md) A5/0304 键鼠，115200/8N1 | 无模拟通道/档位 | 键盘位0..15、鼠标左右位16/17、原生xyz样本。0302 原始自定义数据走独立 Message。 |
| wbus | 25 B W.Bus，100000/8E2 | 0…15 原始 11 位通道，按 remote.wbus_channels 逐通道可选校准 | 数字 CH17/18 位32/33；仅 frame_lost 丢弃本帧、不刷新 Input；failsafe 立即使整个来源无效。 |

DR16 的 0…3、VT03 的 0…4 按 364/1024/1684 归一化。DR16 AUX 的可接受原始范围更宽，默认保留 raw，避免把端点假定为普通摇杆。W.Bus 默认没有归一化配置。键位按接收协议合同处理；应用不应把未知/未使用通道当作有效控制指令。

`remote.offline_ms` 默认 300 ms，范围 1…60000；Input 对字段检查新鲜度。VT02 内置来源在启用 TX 后，可用 `SRNOS_VT02Send` / `SRNOS_VT02Flush` 显式发送并等待完整 A5 帧。设备对上行命令的兼容性须按型号验证。[VT02 接口](VT02/README.md)

W.Bus 的单次 `frame_lost` 仅由解码器累计计数，不发布该帧的通道/按键，也不改变 Input sequence、epoch、事件或时间戳。此前有效字段按原时间自然过期；连续 LOST 不会延长在线或控制许可。`failsafe` 优先于 `frame_lost`，两标志同时置位也立即发布失效；正常帧恢复会改变 epoch，应用仍需执行自己的重新使能要求。UART 错误、溢出和流重置依然发布 INPUT_FRAME_LOST 使来源失效，与接收机单帧 LOST 不同。更严格的控制超时（例如父项目 50 ms）由消费者在原有效字段时间上判断。

VT02/DR16/VT03/W.Bus 解码器均保留独立公开接口，允许应用在未启用内置绑定时自行 Init/轮询同一协议的另一实例。端口只有一个所有者；使用内置来源时不能再由父项目 Init/Poll 同一端口。DR16/VT03 Config 的 frame_callback 每个解码帧调用一次，W.Bus Framer 的回调在 Init 后设置；回调借用帧，仅在接收任务内有效。每帧发布可保留同次 Poll 中按下后立即松开的边沿与相对增量，不把多个帧压成一个按键状态。

InputIO 只在有物理接收器、远程 VT03 桥或消息 UART 时创建，优先级 47、3072 B 栈、每轮相对等待 1 ms。Serial 负责 DMA/错误恢复；检测字节流溢出/硬件错误时清除未完成帧并使来源失效，后续完整有效帧恢复。每次 Poll 有读取上限，不因持续输入而无限运行。DR16 没有 CRC，按字段范围/帧长度同步的能力有限，不能提供强完整性保证。

VT02/VT12 双向完整配置见 [接入指南](../../../Docs/VT02VT12.md) 与 [VT02VT12 示例](../../../Examples/VT02VT12/README.md)；其他来源完整配置见 [InputMessages](../../../Examples/InputMessages/README.md)，串口绑定示例见 [PrototypeBindings](../../../Examples/PrototypeBindings/README.md)，W.Bus 独立解码接口见 [WBus](WBus/README.md)。

远程 VT 的 RouterLink 消费者区分全链复位和设备输出复位：收到 `DEVICE_RESET_REQUIRED` 时携带事件的 session 确认该实体代次，迟到的旧会话事件不能确认新设备状态；不清 VT/Input/Message、不重新绑定 UART；板间会话复位仍按原流程清输入和待发数据。设备离线不能借此改变遥控来源的 online。
