# 主控连接 FDCAN Router

主控通过一条专用 FDCAN 链路访问独立 Router 板上的 Classic CAN 电机、融合姿态和 VT03/VT13 接收机。SDK 提供主控客户端。Router 板运行由独立父工程构建的固件，两端使用 v5 线协议。

## 构建与配置

主控父工程配置 CMake 时传入 `-DSIRINEMBEDOS_CAN_ROUTER_CLIENT=ON`，或在现有应用 SDK 配置头中定义 `SRNOS_CAN_ROUTER_CLIENT_ENABLE 1`。默认关闭，关闭时声明主控链路返回 `SRNOS_CAN_LINK_UNAVAILABLE`。启用后应核对最终固件 map 中的 D1 余量。协议队列和远程 CAN 路由表使用静态存储，复用所选原生 CAN 的收发线程。

以下是 C++ 父工程的启动配置片段。主控 CAN1 连接 Router CAN1，示例电机接在 Router CAN2。位速率应与对端一致，电机模式及量程应与驱动器设置一致。

```cpp
#include <SirinEmbedOS/Core/C/Fault.h>
#include <SirinEmbedOS/Devices/Motors/DM/DM.hpp>
#include <SirinEmbedOS/IO/CAN/Link.h>
#include <SirinEmbedOS/Kernel/Startup.h>

static SRNOS::Devices::DMMotor motor;

extern "C" void SRNOS_ApplicationConfigure(SRNOS_SystemConfig *config)
{
    using namespace SRNOS::Devices;
    config->can[0] = {SRNOS_CAN_MODE_FD, 1000000u, 5000000u, true};
    const SRNOS_CANLinkConfig link{SRNOS_CAN_LINK_MASTER, 1u, 1u};
    SRNOS_ASSERT(SRNOS_CANLinkConfigure(&link) == SRNOS_CAN_LINK_OK);

    const DMConfig dm{DMModel::DM4310, 1u, 0u, DMMode::MIT, {12.5f, 30.f, 10.f}};
    SRNOS_ASSERT(motor.registerCan(SRNOS_CAN_CH_REMOTE2, dm, 2u) == 0);
}
```

两端的链路控制器分别选择 CAN1～3，编号可以不同。`SRNOS_CAN_CH_REMOTEn` 中的 n 对应 Router 上标注的物理 CAN 编号。链路占用对端 CAN1 时，可注册 REMOTE2～4。C610、C620、GM6020、DMMotor 和 LK8016E 的注册信息用于生成映射，包括反馈过滤、周期命令、可靠事件和停止帧。远程 raw 订阅缺少生成映射所需的描述。启动时冻结映射，重连沿用同一张表。

## 链路与设备状态

每个持有控制状态的任务在启动阶段调用 `SRNOS_CANLinkSubscribe()`，在周期边界调用 `SRNOS_CANLinkPollEvent()`。首次连接及断线后，任务收到 `RESET_REQUIRED` 时清除自己的目标、积分和使能意图，再调用 `SRNOS_CANLinkAcknowledgeReset()`。全部消费者确认后，主控才发送 ACTIVATE 并等待对端 READY_ACK。

任务在 `business_ready` 成立时使用远程设备。单个设备收到 `DEVICE_RESET_REQUIRED` 时，只清理对应实体，并以事件中的 entity、generation 和 session 调用 `SRNOS_CANLinkAcknowledgeDeviceReset()`。设备输出准入由 `SRNOS_CANLinkGetDeviceStatus()` 查询，反馈在线状态由电机对象提供。成功入队、对端接纳和设备实际反馈分别可观测。详见[公共 CAN Link 接口](../Include/SirinEmbedOS/IO/CAN/Link.h)。

## 可选输入

- **INS**。主控启动时通过 `SRNOS_INSConfigureRemote()` 请求发布周期和允许的最大年龄。任务调用 `SRNOS_INSGetAttitudeFrom(SRNOS_INS_SOURCE_ROUTER, &attitude)` 并检查 `SRNOS_INS_VALID`。104 字节姿态由两帧组成，完整重组后发布。过期、失去同步或断线会撤销有效性。[INS 接口](../Include/SirinEmbedOS/Services/INS.h)
- **VT03/VT13**。设置 `config->remote.vt03_router_port` 为接收机在对端的物理 UART，同时启用 `video_link_enabled`，本地 `vt03_port` 留空。主控通过既有 Input 读取逐帧遥控，通过 VIDEO Message 收取 0x0311，通过 VideoLink 请求 0x0310 回传。分片入队成功仅说明主控已复制数据，端到端回传还取决于接收设备。链路复位时清理旧输入与 VIDEO 待处理消息。[遥控接入](../Source/Services/RemoteControl/README.md)
