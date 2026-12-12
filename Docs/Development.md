# SDK 开发与验证流程

用于在固定平台上扩展或维护 SDK。父项目入门见 [QuickStart](../QuickStart.md)，接口合同见对应模块 README；变更记录写入模块 CHANGELOG，跨模块或公共合同变更同时记入根 CHANGELOG。

## 选择修改位置

| 需求 | 位置与边界 |
|---|---|
| 机器人控制、状态机、机构参数 | 父项目 App/Config，不加入 SDK 默认服务。 |
| 复用算法、设备协议 | Source/Algorithms 或 Source/Devices；对外声明放 Include/SirinEmbedOS。 |
| 总线仲裁、异步事务与收发队列 | Source/IO；说明期限、buffer 生命周期和调用上下文。 |
| 共享服务或后台 worker | Source/Services；由 Kernel 装配，应用只声明配置。 |
| 引脚、handle、DMA、IRQ、启动/内存适配 | Board/Support；按 [BoardSupport](BoardSupport.md)登记，生成代码遵循 USER CODE 边界。 |
| CubeMX 外设配置 | Board/OMNICTL2_3.ioc；使用 Board/generate.py，检查生成差异。 |

## 实施步骤

1. 查看工作区差异及模块 README/CHANGELOG，确认当前调用链、资源所有者和公共接口；历史问题先复现，不据旧日志假定仍存在。
2. 公共 API 写清单位、返回值、超时、任务/ISR 上下文和所有权。启动配置完成校验后冻结，恢复不能重绑硬件架构。
3. 修改显式 component.cmake 清单，不依赖目录扫描装配。不要为假想硬件增加 backend 或为每个接口新增线程。
4. 用主机测试覆盖实际行为；涉及队列/并发时覆盖容量、超时、错误和回绕。示例标明完整程序还是集成片段。
5. 构建相关固件；资源变化检查 ELF/map，硬件行为变化另做对应实板验证。未连接 PCB 时明确停留在离线证据。
6. 将最终用法和示例更新到 README；本次原因、兼容性、检查结果和待验事项只记 CHANGELOG。

## 父项目任务开发约定

任务拆成 init / step / cleanup，优先通过 ThreadCreate 保存可管理句柄。先准备资源再启用生产者；Create 成功与 init 成功分开检查。停止生产者后 RequestStop / Join / Delete，只有 Delete 成功才释放参数。生命周期完整示例见 [Kernel](../Source/Kernel/README.md)。

## 构建检查

从 SDK 根目录运行；需要 QuickStart 中的工具链 PATH：

```sh
cmake --preset Debug -DSIRINEMBEDOS_EXAMPLE=Minimal
cmake --build --preset Debug -j 8
cmake --preset Release -DSIRINEMBEDOS_EXAMPLE=Minimal
cmake --build --preset Release -j 8
python3 Tools/Debug/check_i2c_timing.py
```

Minimal、InputMessages 和 VT02VT12 可通过 `SIRINEMBEDOS_EXAMPLE` 选择。其余 API 用法示例通过父工程接入，包括 [独立 C 文件的启动任务](../Examples/StartupTask/README.md) 和 [CAN FD](../Examples/CANFD/README.md)。构建只生成固件，不自动下载；父项目应独立配置和构建，核对公共头隔离、最终 ELF 与资源预算。

只做编译验收时，使用独立目录，例如 `cmake -S . -B /tmp/sirinos-minimal-debug -G Ninja -DCMAKE_BUILD_TYPE=Debug`，再执行 `cmake --build /tmp/sirinos-minimal-debug -j 8`；其他配置各用独立目录。临时父项目、公共头编译片段和日志放在仓库外或已忽略目录，不加入 SDK 默认依赖。独立公共头分别用 C11/C++17 编译，父项目仅链接 `SirinEmbedOS::Platform`；编译检查不执行产生的程序，也不证明并发、控制和硬件行为。

Git 分发不包含测试套件、专用实机测试固件或原始验证材料。本地已配置私有测试目录时，可从 SDK 根目录运行 `python3 Tests/run_host_tests.py`；这不是公开检出的必需构建步骤。私有测试源码和 BringUp 依赖必须保持忽略且未跟踪。历史变更记录只说明当时的实现与验证范围。

## 资源与板端验收

- map 给出静态分配和预留，不能代替 heap 当前/历史最小余量或任务栈水位。常规监控不周期扫栈；专用观测会扰动调度。
- 固定服务的启动预算由各模块根据栈/队列定义和保守余量提供，Kernel 汇总；Input/Message 的预算还依赖已完成的注册。比较配置时区分注册前预检与冻结前终检。
- 本地 Classic CAN 保留四个 ITCM 上下文；remote 最多三个普通 BSS 槽，每槽默认 16 adapter、32 route、16 one-shot、4 group。RouterLink v5 manifest 的 64 条上限包含 STOP、Stream 与 Packet，八消费者、64 trace、测量回执和 lifecycle ops 都要计入最终 map，不能沿用 v1 的静态字节数或历史栈水位。容量见 [CAN](../Source/IO/CAN/README.md#逻辑通道与板间链路声明)。普通 FD TX 缓存仅为冻结成 FD、未被 RouterLink 独占的物理通道在启动期分配；专用 RouterLink 使用自身有界队列和最多两帧在途，不分配该路 64-slot FD heap 队列。这些均非 DMA 缓冲，默认 Classic 余量不能外推其他组合。
- DMA staging 保持可达 SRAM、对齐和 cache 合同；ITCM/DTCM 不能随意用于 DMA。链接段调整需核对早期清零/复制。
- 系统启动、设备 READY、有效数据、吞吐、期限和故障恢复分别取证。双板 v2 还须核对固定映射重连、新 session/generation、初次及故障后的八消费者独立 reset ACK、`business_ready` 门控、断链期间写目标后清零、STOP 白名单、DM 四模式/共享 SID 与 LK 增量取消。软过期/反馈缺口/队列溢出应继续服务，事件超时、250 ms 心跳和 `max(100 ms, 5×period)` 指令租约应触发停止复位；板间及原生下游 bus-off、取消完成后额度归还、250 ms 再恢复与 HAL ERROR 无法重入的限制需单独验收。CAN4 SPI/硬件在途不可撤回，不能以软件清队列代替停机证明。
- 低速 TimeUs 偏移/RTT 与 trace 只观测软件接纳/交付，uncertainty 不是硬件证明的上界，也不参与控制截止；应与外部测量比较。日志、断点、回执和扫栈自身会影响调度。编译、主机测试与具体板测分别记录在[根变更记录](../CHANGELOG.md)和 [CAN 记录](../Source/IO/CAN/CHANGELOG.md)；单电机及 CPU 暂停恢复不能替代 DM/LK、CAN4、物理断线/bus-off 或混合负载验收，栈水位样本也不是最坏栈证明。

- 未实现的接口不在文档中承诺；FatFs、硬件看门狗监督等能力应先确认真实需求，再设计实现与验收。

历史记录不能自动外推为当前固件已修复或仍失败。

<a id="2026-10-03-初检遗留问题"></a>

旧文档链接的初检问题清单位于 [CHANGELOG 历史条目](CHANGELOG.md#2026-10-03-初检遗留问题)。使用该清单时，先按当前源码复现，再判断是否仍需修复。


## 不暂停目标的运行采样

确认当前 IOC 的实际型号后配置烧录器；当前板为 STM32H723VGH6（TFBGA100）。烧录和运行采样使用不同的连接流程：下载/复位本来会改变现场，不能计入连续运行窗口。

`attach` 或 Commander 的只读命令仍可能执行厂商目标初始化，并短暂扰动时钟、调度和在途报文。命令前后均显示 CPU 正在运行，不能证明连接过程中从未受扰动。微秒计时和 INS 连续性优先使用 USB CDC；保留主机连接时刻、板端序号、有效性边沿和丢弃计数，分别统计无探针窗口与连接窗口。不要通过放宽数据年龄或清零错误计数隐藏连接影响。

已确认不会暂停目标的通用 `Cortex-M7` 连接可用于运行中只读采样；具体 J-Link 版本、探针和目标组合仍须做 CDC 对照验证。通用内核配置只用于连接和读数，不能据此假定具备本 MCU 的 Flash 算法。新建会话前核对探针占用，结束后确认目标运行状态并释放连接。

CDC 日志同样需要核对丢弃：队列/后端提交成功不等于主机收到，读取对应 CDC 的发送丢弃、错误与队列统计，并检查每组汇总序号连续性。累计最大值包含启动和此前调试阶段，应与本窗口新增事件区分。
