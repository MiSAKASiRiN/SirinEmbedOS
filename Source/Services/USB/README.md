# USB 设备与主机连接

本服务装配双 CDC、日志/SirinLink 传输、描述符与协议栈生命周期；板级 PCD、FIFO、端点及 PA11/12 接线由 Board/Support/USB 持有。CDC0 用于 ASCII 日志，CDC1 用于 SirinLink 二进制协议。

## 使用示例

在应用唯一配置入口开启需要的服务，SDK 在启动线程负责 `SRNOS_USBStart()`；应用不再次调用启动函数：

```c
#include <SirinEmbedOS/Kernel/System.h>

void SRNOS_ApplicationConfigure(SRNOS_SystemConfig *config)
{
    config->usb_enabled = true;
    config->logging_enabled = true;
    config->sirin_link_enabled = true;
}
```

应用发送日志使用 [Logging](../Logging/README.md)，业务命令及遥测使用 [SirinLink](../SirinLink/README.md)。不要直接操作 CDC transport、USB class context 或 PCD。USB 启动成功不等于主机已枚举、DTR 已打开或数据已送达。

## 生命周期与资源

内部启动先执行板级准备，然后初始化通道、日志和类；准备失败直接返回，协议栈中途失败执行 DeInit 后允许重试，成功后重复启动返回 false。固定 AL94 双 CDC class context 使用静态数组，EP0 SET_CONFIGURATION/Init 不调用分配器；新增 class 必须重新核对 IRQ 上下文、存储所有权和预算。

## 诊断示例

在 SDK 根目录执行：

```sh
# 已准备 SirinLink Python 环境时，列出实际串口并区分 CDC0/CDC1：
python3 -m serial.tools.list_ports -v
```

主机回归检查启动失败、重试、重复启动和回调隔离；实际 USB 枚举、拔插和 PCD 时序需要板端验证。主机环境准备及串口工具见 [Tools/SirinLink](../../../Tools/SirinLink/README.md)，修改和历史结果见 [CHANGELOG](CHANGELOG.md)。

## 可选独立 ECM personality

编译期 `SRNOS_NETWORK_EXTENDED_ENABLE=1` 加启动配置 `usb_ecm_enabled=true`，
选择 CDC ECM 1.2，使用控制接口 0、数据接口 1（alt 0/1），bulk IN/OUT 端点 1、
中断通知端点 2。现有 H723 内置 PHY 按 Full Speed 运行；未宣称 High Speed 吞吐。
USB 准备失败仍返回 false。描述符中的 host MAC 与设备侧 MAC 分离，均由 UID
生成 locally administered unicast 地址；设备身份使用完整 UID。

在 ECM personality 下，SirinLink 和普通日志使用网络传输。主机必须先握手，随后可同时使用参数、UDP 遥测和绑定的 TCP 日志。[主机会话](../../../Docs/USBHost.md)

默认构建不启用
ECM，也不保留 ECM/TCP 的大缓冲。ECM Class 使用静态 RX/TX 各 4 帧，组帧以短包/ZLP
结束，不把 USB 包边界误作 Ethernet 帧边界；满/超限帧丢弃，TX 排队寿命 100 ms。
USB IRQ 不分配内存、不调用网络栈，网络 worker 是帧消费者。

父项目在启动配置的 `usb_ecm_identity` 中提供 VID、PID、BCD 设备版本、厂商与产品名。两个字符串各为 1 至 63 字节可打印 ASCII。配置冻结时校验必填身份字段，设备序列号沿用板级 UID。见 [Network](../Network/README.md)。
