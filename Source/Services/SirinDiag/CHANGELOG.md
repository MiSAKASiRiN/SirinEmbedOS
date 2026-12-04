# Changelog

## 2026-12-05

- 引入 profile 1 数值诊断会话，复用 SDK 的 SirinLink V2 编码、COBS 和 CRC。父项目提供设备和来源描述、信号、样本及状态数据。
- 主机回环使用父项目目录和模拟采样，验证分页、请求重放、UDP 绑定、订阅与重连。SirinDiag 的 Swift 通信核心完成八路订阅、状态监视和连续收流。独立父项目使用不同端口、revision、非连续对象 ID 和 bool 信号完成互通。MCU 端完成交叉编译链接，本次未烧录。
