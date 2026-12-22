# 初始化配置

CMake 通过 `sirinos_config` 向 SDK 和应用统一传递 `SRNOS_CAN_DEBUG`。仅 Debug 构建取值为 1，其余配置为 0。应用以 `#if SRNOS_CAN_DEBUG` 包围[达妙单次调试](../Source/Devices/Motors/README.md#达妙单次调试)调用，不在应用配置头重定义此标志。

父项目在一处实现 `SRNOS_ApplicationConfigure(SRNOS_SystemConfig *config)`。进入回调时，SDK 已经填入本板默认配置。应用只覆盖自己使用的字段：电机接哪一路 CAN、各 UART 接什么设备、启用哪些协议、注册哪些业务任务。固定板卡的 HAL、DMA、IRQ 和 RTOS 初始化由 SDK 完成。父项目构建模板见 [QuickStart](../QuickStart.md#创建父项目)。

父项目可在 SDK 配置头设置 `SRNOS_MONITOR_ADC_PERIOD_MS` 为 1000（默认）、10 或 1。选用 1 ms 会提高监测线程优先级。采样、读取及运行统计的时序见[系统监测](../Source/Services/SystemMonitor/README.md)。

使用双板通信前，在父工程 CMake 的 `add_subdirectory` 之前设置 `SIRINEMBEDOS_CAN_ROUTER_LINK_ROLE` 为 `MASTER` 或 `ROUTER`。默认 `OFF`。详见 [RouterLink 编译角色](FDCANRouter.md#编译角色)。[INS 参数](INS.md#配置和读取) 通过启动回调内的 `config->ins` 设置。

双板 CAN 资源映射见 [CAN 逻辑通道与链路独占](../Source/IO/CAN/README.md#逻辑通道与板间链路声明)。先声明链路和本地 FD+BRS 配置，再订阅需要复位确认的控制任务并注册远程电机；SDK 在冻结前生成业务、STOP、INS 流与 VT03 包声明合计最多 64 条映射。调度后自动握手，应用启动不等待远程连接；主控消费者先确认当前复位代次，链路才发送 ACTIVATE；消费者不能等待 READY 后才清理。必须查询 `SRNOS_CANRouterLinkGetStatus()` 返回副本中的 `business_ready` 后才提交目标或使能，单看传输 READY 不够。可恢复故障清目标并自动重连同一冻结映射，运行中不改配置；不兼容配置保持关闭。setter 仍可缓存提前写入的值，但 SDK 在业务开放前再次清除，不会自动恢复这些目标。

MASTER 最多登记八个消费者，每个控制任务独立确认当前 reset generation。以下是需集成的 C++17 片段：配置阶段在 `SRNOS_CANRouterLinkConfigure()` 成功后调用 `register_router_link_consumer()`；控制任务每个周期先调用 `router_link_business_allowed()`，false 时不写非零目标或提出使能。实际 PID、状态机和控制目标应在标明位置一并复位。

远程融合姿态另用 `SRNOS_INSConfigureRemote()` 在链路声明后登记 `{period_ms, max_age_ms}`（例如 `{2, 5}`）；Router 启用本地 INS。请求进入同一冻结映射，READY 后才传输。两侧均用 `SRNOS_INSGetAttitudeFrom(source, &attitude)` 读取 `SRNOS_INSAttitude`；旧 getter 仍只读本地。远程 VALID 还要求可用的软件时钟映射与新鲜度，详细例子见 [INS](INS.md#通过-fdcan-router-读取融合姿态)。

```cpp
#include "SirinEmbedOS/IO/CAN/RouterLink.h"
#include "SirinEmbedOS/Core/C/Fault.h"

static SRNOS_CANRouterLinkConsumer motion_consumer;
static float pid_integral;
static bool enable_requested;

void register_router_link_consumer() {
    SRNOS_ASSERT(SRNOS_CANRouterLinkSubscribe(&motion_consumer) == SRNOS_CAN_ROUTER_LINK_OK);
}
bool router_link_business_allowed() {
    SRNOS_CANRouterLinkEvent event{};
    if (SRNOS_CANRouterLinkPollEvent(motion_consumer, &event) &&
        event.kind == SRNOS_CAN_ROUTER_LINK_EVENT_RESET_REQUIRED) {
        pid_integral = 0;
        enable_requested = false;
        // 在这里清除本任务的其他控制器、机构状态和目标，再确认。
        (void)SRNOS_CANRouterLinkAcknowledgeReset(motion_consumer, event.generation);
        return false;
    }
    SRNOS_CANRouterLinkStatus status{};
    return SRNOS_CANRouterLinkGetStatus(&status) && status.business_ready;
}
```

初次启动也要求确认；每个任务使用自己的 consumer，旧 generation 确认无效，读取事件不会替其他任务确认。SDK 不在高优先级 CAN worker 调用应用控制回调。重新开放后由应用重新提交目标与使能请求；把非零目标写入复位确认过程会被 SDK 的最后一次清缓存删除。无消费者时确认条件自动满足，并不表示应用控制器已经复位。

远程 VT03/VT13 通过 `remote.vt03_router_port` 请求 Router 的一个真实 UART；Router 固件只设 `remote.vt03_export_enabled=true`，两端均启用 `video_link_enabled`。Router 在启动时预留一套串口队列及同步对象，首次合法握手确定端口后自动启动 921600/8N1 RX/TX，随后冻结；不在 Router 的 `serial[]` 中重复声明该端口。可选 USART1/USART6/UART8/UART9，已占用端口及 UART7 被排除。主控仍使用 `InputFind("vt03")`、VideoLink 和 VIDEO Message API；来源有效性另看 Input 状态，链路 READY 不代表接收机在线。[双向配置与限制](../Source/Services/RemoteControl/README.md#经-router-使用-vt03vt13)

## 什么时候注册

| 阶段 | 父项目在这里做什么 |
|---|---|
| 静态初始化或 `SRNOS_ApplicationConfigure` | 声明只读遥测和持久化业务参数。配置回调内设置 CAN 模式、串口格式、服务开关和固定任务列表，并可注册 CAN 电机适配器。 |
| `config->bind_channels` | SDK 已按配置创建串口通道，内置协议已取得各自的所有权。此时可获取尚未占用的通道并 Claim，初始化自有协议或 RS485 端点，登记 Message 订阅、VideoLink 遥测路由。返回 `false` 会阻止启动。 |
| `config->sirin_link_setup` | 启用 SirinLink 时，SDK 在内置路由后调用此回调，可登记父项目命令、handler 和发送主题。此时 Input 与 Message 的目录已经冻结。回调返回注册结果。 |
| 调度启动后 | SDK 尝试加载启动参数并启动已启用的 USB，然后放行启动列表中的任务与 `SRNOS_ApplicationMain()`。应用在任务中执行收发、读取反馈、发布遥测；需要管理句柄时可在此创建任务。 |

前三阶段只做声明与注册，避免阻塞 I/O 或创建线程。电机对象、回调参数和启动任务名须在使用期间有效。SDK 会校验通道模式、协议冲突及启动资源预算，再冻结配置。具体顺序见 [Kernel](../Source/Kernel/README.md#输入与消息启动顺序) 和 [SirinLink 注册顺序](../Source/Services/SirinLink/README.md#启动注册与容量)。

## 示例：CAN1 电机、UART9 遥控和 USART6 消息

下面是一个完整的 C++17 配置文件 `App/config.cpp`。例中设备号 1 的 C620 接 CAN1，VT03 接 UART9，另外用 USART6 收发父项目自定义 Message。端口按实际接线选择。读取 VT03 遥控只需 RX；USART6 上的 Message 协议需要 8N1、RX/TX 全双工。

```cpp
#include <SirinEmbedOS/Core/C/Fault.h>
#include <SirinEmbedOS/Devices/Motors/C620/C620.hpp>
#include <SirinEmbedOS/Kernel/System.h>
#include <SirinEmbedOS/Services/Message.h>

static SRNOS::Devices::DJI_C620 motor{1};
static SRNOS_MessageRoute status_route;

static bool bind_routes(void *)
{
    SRNOS_MessageRouteConfig route{};
    route.transports = SRNOS_MESSAGE_UART;
    route.endpoint = SRNOS_SERIAL_USART6;
    route.service = 0x40;
    route.type = 1;
    route.max_payload = 20;
    route.max_age_ms = 1000;
    route.depth = 1;
    route.policy = SRNOS_MESSAGE_LATEST;
    return SRNOS_MessageRegister(&route, &status_route) == SRNOS_MESSAGE_OK;
}

void AppConfigureDevices(SRNOS_SystemConfig *config)
{
    config->can[0] = {SRNOS_CAN_MODE_CLASSIC, 1000000u, 0u, false};
    motor.set_give_cmd(0);
    SRNOS_ASSERT(SRNOS::Devices::DJI_C620_AttachCan(
        SRNOS_CAN_CH_NTFDCAN1, &motor, 2) == 0);

    SRNOS_SerialConfig remote{};
    remote.port = SRNOS_SERIAL_UART9;
    remote.baud_rate = 921600;
    remote.data_bits = 8;
    remote.stop_bits = 1;
    remote.parity = SRNOS_SERIAL_PARITY_NONE;
    remote.mode = SRNOS_SERIAL_DUPLEX;
    remote.rx_enabled = true;
    config->remote.vt03_port = remote.port;

    SRNOS_SerialConfig messages = remote;
    messages.port = SRNOS_SERIAL_USART6;
    messages.baud_rate = 115200;
    messages.tx_enabled = true;
    config->messages.uart_port = messages.port;

    config->serial[0] = remote;
    config->serial[1] = messages;
    config->serial_count = 2;
    config->bind_channels = bind_routes;
}

SRNOS_MessageResult AppReadStatus(SRNOS_MessageInfo *info, uint8_t *data, size_t capacity)
{
    return SRNOS_MessageReceive(status_route, info, data, capacity);
}
```

**并入 QuickStart**：在父项目的 `sirinos_add_firmware(...)` 源文件清单加入 `App/config.cpp`。在 `App/app_main.cpp` 声明 `void AppConfigureDevices(SRNOS_SystemConfig *);`，并在已有的 `SRNOS_ApplicationConfigure` 中调用 `AppConfigureDevices(config);`。这个例子负责完整的两项串口表；已有端口或绑定回调的项目应合并条目和回调，保留原有所有者。

- **CAN 电机**。C620 的构造参数 `1` 是电调设备号，该型号对应反馈 ID `0x201`。Attach 的第一个参数选择 CAN1，最后一个参数 `2` 是发送周期（ms）。注册成功后 Router 会周期发送同组电机的命令，即使初始命令为零。运行期用 `motor.snapshot(state)` 读取反馈并检查 `state.online` 和时间戳。各电机型号对应的标识符、单位和分组方式见 [电机适配](../Source/Devices/Motors/README.md)。
- **VT03/VT13**。SDK 取得 UART9 后自动注册名为 `vt03` 的 Input 来源。任务用 `SRNOS_InputFind("vt03")` 和 `SRNOS_InputReadSnapshot()` 读取摇杆、档位、键鼠。需要双向图传时，在复制串口配置进数组前设 `remote.tx_enabled = true`，并设 `config->remote.video_link_enabled = true`；遥测路由可在同一个 `bind_routes` 中注册。[VT03 快照示例](../Source/Services/RemoteControl/README.md#vt03vt13-接入) · [VideoLink 注册示例](../Source/Services/VideoLink/README.md#启用与注册)
- **自定义协议**。例中的 USART6 由 Message 服务占用，对端发送 V2 COBS 格式的 EVENT，service/type 为 `0x40/1`。任务调用 `AppReadStatus`，按 `SRNOS_MESSAGE_OK`、`SRNOS_MESSAGE_EMPTY` 等结果处理；成功时 `info->length` 是实际字节数。若业务有自己的线格式，可改为在 `bind_channels` 里获取并 Claim 原始通道，由自己的任务解析。两种方式各自独占端口。[Message 线格式](../Source/Services/Message/README.md#传输与协议) · [原始 UART 完整绑定](../Source/IO/Serial/README.md#原始-usart6-接入示例)

## 其他常用配置

| 设备或协议 | 配置要点 |
|---|---|
| DR16 / WFLY W.Bus | 选择 RX 端口并配置 100000、8E2，设置 `remote.dr16_port` 或 `remote.wbus_port`。RX 反相按接收机输出和板上电路选择。[串口接线示例](../Examples/PrototypeBindings/README.md) · [W.Bus](../Source/Services/RemoteControl/WBus/README.md) |
| VT02/VT12 | 单独分配 115200、8N1、非反相 UART，设置 `remote.vt02_port`。键鼠走 Input，`0x0302` 自定义数据走 Message。[VT02/VT12 指南](VT02VT12.md) |
| 裁判 / RS485 | 裁判使用 115200、8N1、RX/TX 并设置 `referee_port`；板上 RS485 固定 UART7，用 RS485 模式并在绑定回调登记端点。[裁判](../Source/Services/Referee/README.md) · [RS485](../Source/IO/RS485/README.md) |
| 自定义 SirinLink 主机命令 | 保留 USB 和 SirinLink，设置 `config->sirin_link_setup`。在该回调调用 `SRNOS_SirinLinkRegisterExec()` 并返回结果，主机通过 CDC1 或 ECM 协议 TCP 调用命令。普通 Message UART 提供 V2 EVENT 收发；完整主机命令和参数服务共用 SirinLink。[可编译命令注册示例](../Source/Services/SirinLink/README.md#父项目注册) |
| ECM 与有线消息分流 | 配置 ECM 后开启 Ethernet 和 `network.message_lan.enabled`，声明独立子网和 Message UDP 端口。参见[配置与预算](../Source/Services/Network/README.md#ecm-与有线消息分流)。 |
| USB 网卡主机服务 | 启用网络扩展，在启动配置填写 USB 身份、协议 TCP、遥测 UDP 与可选日志 TCP 端口。诊断描述可在 `sirin_link_setup` 中按需注册。[配置片段与资源预算](USBHost.md) · [诊断目录](../Source/Services/SirinDiag/README.md) |
| 日志与只读遥测 | 默认 CDC0 输出文本日志；若添加 UART 日志后端，还需分配独占的 TX 端口。只读变量登记名称、单位、类型、主机订阅频率上限，在采样任务中发布带时间戳的值。[Logging](../Source/Services/Logging/README.md) · [遥测示例](../Examples/Telemetry/README.md) |
| 可修改并保存的变量 | 注册带稳定 ID、默认值和范围的 `Persistent<T>`，设置非零 `parameter_application_id` 和兼容版本。保留 `storage.enabled`、`load_parameters` 以启用启动加载；通过主机保存时还需启用 USB、SirinLink 和 `sirin_link_storage_enabled`。运行期 WRITE 更新 RAM，显式 SAVE 写入 EEPROM。多项参数在同一业务周期用 `SRNOS_ParametersSnapshot()` 读取一致副本。[配置及一致快照示例](../Examples/Parameters/README.md) · [EEPROM 布局](Storage.md) |

启用独立 Router 板时，先声明主控链路，再注册远程电机、INS 或 VT 输入。[FDCAN Router 主控配置](FDCANRouter.md)

## 编译期资源预算

串口用途和协议属于启动配置。要调整 SDK 允许覆盖的对象池、堆或默认任务栈容量，在父工程的 `add_subdirectory(SirinEmbedOS)` **之前**传入一份存在的配置头：

```cmake
set(SIRINEMBEDOS_CONFIG_HEADER "${CMAKE_CURRENT_SOURCE_DIR}/Config/sdk_config.h"
    CACHE FILEPATH "Application SDK configuration")
```

例如 `Config/sdk_config.h` 中的 `#define SRNOS_APP_OBJECT_POOL_BYTES (32U * 1024U)` 选择了默认的应用对象池容量。同一构建内 SDK 与应用共用该配置。增加 FD 通道、消息队列或任务后，启动阶段 SDK 按注册结果复核 `SRNOS_SystemHeapBudget()`；链接 map 用于检查静态段和内存预留，运行余量通过 `SRNOS_KernelGetResources()` 读取。[Kernel 资源预算](../Source/Kernel/README.md#有界资源与预算)

heap_5 默认由 DTCM 64 KiB 和 D1 128 KiB 组成。父项目可在共享配置头中重新分配两区，例如以下配置保持总量 192 KiB，将 12 KiB 预留从 D1 移至 DTCM：

```c
#define SRNOS_HEAP_DTCM_BYTES (76U * 1024U)
#define SRNOS_HEAP_D1_BYTES   (116U * 1024U)
```

这不会增加物理 RAM 或改变应用对象池、服务队列容量。必须检查本固件 DTCM 数据末端与 MSP 下界的间隔、D1 链接余量，以及启动和混合负载下的 heap 状态；不同分区也会改变分配落点与可用连续块。两区均不提供 DMA 分配，UART/以太网 DMA 缓冲仍由板级支撑放在指定的 D2/D3 段。MSP 和 libc arena 是独立保留区，不属于这 192 KiB heap。

以下两个开关独立生效，均默认为 0。在共享配置头中将需要的项设为 1，重新编译 SDK 与应用。

| 开关 | 静态存储 | 启动堆预算 |
| --- | --- | --- |
| `SRNOS_CAN_TASKS_DTCM` | DTCM 中的七个 CAN 线程栈与控制块，当前共 29,456 B | 固定项按 48 KiB 减去静态存储大小计入，详见 [Kernel](../Source/Kernel/README.md#有界资源与预算) |
| `SRNOS_REFEREE_STATIC_D1` | D1 中的裁判线程栈、控制块、绑定串口的互斥锁及 TX 队列，当前共 5,400 B | 绑定时免计 4 KiB 线程预算和一个 2,560 B 通道预算。共享 Serial 线程照常计入 |

开关不会自动缩小 `SRNOS_HEAP_DTCM_BYTES` 或 `SRNOS_HEAP_D1_BYTES`。静态存储占用对应区域的链接空间，启用裁判静态存储但未绑定端口时也应检查 map。实际字节数随 RTOS 配置和对齐变化。
