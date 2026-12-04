# Changelog

## Unreleased — 2026-12-05 USB 主机会话

- 两个 USB 模式在日志 worker 启动时冻结同一份启动缓存，CDC0 打开或 ECM 日志连接成功绑定后重新回放。主机固件仿真与 H723 实板均核对了启动和实时文本。实板双 CDC 可同时打开两个串口，ECM 经 DHCP 建立直连。在原订阅持续期间重新打开日志，先收到同一启动文本，再收到新日志。主控断电重接后 ECM 重新枚举并恢复协议通信。

## Unreleased — 独立 ECM（2026-12-05）

- 增加编译/启动期显式选择的 ECM class，默认双 CDC 保留；静态四帧 RX/TX、短包/ZLP、UID 派生 MAC、网络连接/速率通知。
- USB 身份由父项目提供。在主机替身上验证两个产品的描述符、altsetting、收发组帧、ZLP 与断链。实机枚举待复测。

## Unreleased

- 2026-09-28：自维护设备句柄、CDC 发送、接口表及描述符表改为 `SRNOS_USB*`，单文件描述符函数/数据、PCD 指针及三个辅助函数改为私有静态对象；保留 HAL/USBD_LL ABI。CDC 分发、发送所有权、启动失败/重试主机测试通过；USB 枚举和板端行为仍待验证。

- 2026-09-28：父应用只调用公开 `SRNOS_USB*` 能力；CDC transport、描述符、PCD 和 class context 是 SDK 私有实现。自维护跨文件符号采用 SRNOS 命名，HAL/USBD_LL 规定回调保留原 ABI；USB PID/接口字符串、双 CDC 端点和线数据保持。Platform 不向父项目导出 middleware 或 HAL include。验证范围为主机与构建；未重新烧录。

- 2026-09-28：CDC 自维护调用统一 SRNOS 命名，内部通道标识改为 HOST_LINK；USB/Middleware 规定入口及描述字符串不变。日志 sink 和 HostLink 通知接入私有接口；本轮没有枚举或拥塞板测。

- 2026-09-28：完成 Support 职责整理；接口/时序/调度保持，固定硬件配置改为板级私有。21 组主机测试与固件集成构建通过；未板测。
