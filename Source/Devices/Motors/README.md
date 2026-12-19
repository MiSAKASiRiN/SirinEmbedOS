# CAN 电机适配

C610、C620、GM6020、DMMotor、LK8016E 可在 RouterLink 的 MASTER 构建中注册到远程逻辑 CAN。OFF 和 ROUTER 构建不保留远程描述、复位、反馈缺口及停止帧回调。主控使用与本地相同的电机对象，链路故障时清理受影响的目标和反馈基线。 [主控接入](../../../Docs/FDCANRouter.md)

C++17 父项目包含 `SirinEmbedOS/Devices/Motors/<型号>/<型号>.hpp`，全部类、状态和装配函数位于 `SRNOS::Devices`，例如 `SRNOS::Devices::DJI_C610 motor{1};`。支持的型号为 C610、C620、GM6020、达妙 DM4310、DM4340 V1.1、DM6006、DM8009P 和 LK8016E。达妙四款使用同一个 DM/DM.hpp 入口。

通过内置注册入口接入时，C610、C620、GM6020 只生成周期项。DM 同时支持周期项和紧急项，紧急命令在发送后端接纳后才清除。上述适配器负责完整初始化自己返回的每个发送项。

反馈帧统一为 `SRNOS::Devices::CANFrame`，底层 POD 为 `SRNOS_CANDeviceFrame`；CAN router 使用自有 `SRNOS_CAN*` 公共接口。对象由父项目持有，注册后的生命周期须覆盖路由使用期。父项目明确选择设备、命令、发送周期和使能行为，包含本模块不会自行驱动电机。

反馈解析 `onRxFeedback()`、离线更新 `tick()` 与 `snapshot()` 使用同一短临界区串行访问状态。解析和独立的浮点换算在临界区外，区内只复制状态、读取前值及必要的多圈累计。快照执行一次有界复制并返回 true，无自旋、重试、动态分配或 RTOS 阻塞；`state()` 返回同样的一致快照。不会因高优先级 CAN worker 抢占应用读取而返回半份状态。

当前固定 Cortex-M7 实现保存 BASEPRI，通过 BASEPRI_MAX 临时屏蔽数值优先级 5..15，并恢复调用者原值；不屏蔽 0..4。允许调度前、任务上下文或数值优先级 5..15 的 ISR，禁止从 NMI/Fault 或 0..4 ISR 调用反馈、tick、快照；可嵌套于已有更强临界区。公共头不引入 HAL/RTOS 依赖，目标实现没有锁等待。实际关中断区耗时仍需在板上测量。

`now_ms` 必须来自同一 32 位毫秒时钟，前进间隔小于等于 INT32_MAX。超时保持 `elapsed > timeout`，默认 100 ms；`tick()` 采样较早、但 RX 已发布更新时刻时，不将无符号减法回绕误判为长时间离线。正常毫秒时钟回绕仍有效。达妙电机在注册时确定超时值，其他型号沿用各自的 timeout setter。LK8016E 的命令与模式一起发布；达妙命令先在临界区外编码，再以短临界区发布整帧。

## 启动路由描述

C610、C620、GM6020、DMMotor 和 LK8016E 的 CAN adapter 提供 `SRNOS_CANAdapterOps.describe`，在配置阶段按索引导出 `SRNOS_CANRouteDescriptor`，用于按实际电机注册生成远程映射。返回 `false` 表示枚举结束；回调只复制固定身份，不读取总线、不修改控制目标、不消费待发使能/失能请求。描述是公共 API 数据，不是可直接复制到链路的线格式。

每个对象先导出 RX 描述，再导出周期 TX 描述；DM 和 LK8016E 另导出事件 TX 描述。RX 周期字段默认 1 ms，作为保守预算输入，不表示实测反馈频率，也不会修改驱动器的发送频率。TX 周期字段为 0，交由路由注册层填入应用声明的周期。

| 适配器 | RX 身份 | TX 描述 |
|---|---|---|
| C610 / C620 | 配置的反馈 SID，默认 `0x200 + motor_id`，8 B | ID 1～4 使用 `0x200`，5～8 使用 `0x1FF`；8 B 周期组合帧，slot 为 `(motor_id - 1) % 4`。 |
| GM6020 | 配置的反馈 SID，默认 `0x204 + motor_id`，8 B | ID 1～4 使用 `0x1FF`，5～7 使用 `0x2FF`；8 B 周期组合帧，slot 为 `(motor_id - 1) % 4`。 |
| DMMotor | 配置的反馈 SID，加 `(data[0] & 0x0f) == (can_id & 0x0f)`，8 B | TX SID 为 `can_id + 0x100 × mode`；Velocity 周期帧 4 B，其余模式 8 B；使能/失能事件始终为 8 B。 |
| LK8016E | `0x140 + id`，8 B，保留不同响应命令 | 同一 SID 的 8 B 周期帧与 8 B 事件帧，分别声明。 |

RX 的载荷掩码用于区分共用 SID 的不同 DM 实体；一个电机的所有描述仍属于同一实体。DJI 的 TX 描述保留组帧槽位，因此映射层可区分同 ID 的不同 slot 与重叠占用，不能仅按 TX ID 将不同电机视作同一设备。C610/C620 的 ID 5～8 与 GM6020 的 ID 1～4 都可能使用 `0x1FF`，接线与槽位规划须避免冲突。

例如 GM6020 ID 3 使用反馈 `0x207`，输出 `0x1FF` 的 slot 2，即 `data[4]`、`data[5]` 的大端原始指令。默认命令为零，注册后的周期组帧仍可能发送；零指令与失能不是同一个状态。远程通道的声明、READY 和发送门控由 [CAN 通路](../../IO/CAN/README.md) 管理，描述回调本身不建立板间连接。

## 远程会话中断与反馈缺口

五类适配器都提供 `transport_reset`、`on_rx_gap` 和纯读取的 `describe_stop`。远程路由在业务门控关闭后清空发送队列，并调用 `transport_reset` 清除对象中的控制目标、待发管理请求及反馈基线；在新会话开放 `business_ready` 前再次复位，断链期间写入的目标不会随重连自动恢复。应用应在 `business_ready` 后重新提交目标，DM / LK 的使能也须由应用重新请求；传输 READY 不代替消费者复位确认。本地 CAN 正常收发不会调用这些远程复位 hook。

| 适配器 | 本地主控对象复位 | Router 下游停止帧 |
|---|---|---|
| C610 / C620 / GM6020 | 原始输出指令清零，反馈离线，下一反馈重建前值基线 | 对应 DJI 组帧 ID 的 8 B 全零载荷；表示零输出指令，不表示驱动器失能。 |
| DMMotor | 清除整份工作指令、使能/失能 pending、在线状态及连续角累计 | 已注册模式的命令 SID，载荷为七个 `0xFF` 加 `0xFD`，沿用 `requestDisable()` 的失能协议。全零 MIT 工作帧不能替代失能帧。 |
| LK8016E | 切回零力矩模式，清除位置/速度/增量目标、pending 和反馈有效状态 | `0x140 + id`，首字节 `0x80`、其余为零，沿用 `request_disable()` 的关闭协议。 |

`describe_stop` 不消费 pending，也不直接发送；链路在启动时冻结完整停止载荷，具体发送、重试和重连门控由 CAN RouterLink 管理。会输出 TX 的自定义远程 adapter 必须同时提供复位、缺口和有效停止帧描述；仅 RX 的 adapter 仍须提供复位/缺口处理，但可以省略停止帧。

源反馈序号有缺口时，只向匹配该 RX 身份的对象调用 `on_rx_gap`，不中断业务、不清控制目标或 pending。DM 共用反馈 SID 时仍按载荷低四位区分对象。缺口使反馈暂时离线；DM 下一帧以当前映射角重建连续角，DJI 下一帧将当前值同时作为前值。LK 的多圈有效标志被清除，必须收到新的 `0x92` 绝对多圈反馈才恢复，其他状态帧不能替代它。缺失期间转过的圈数无法据此恢复。

## 达妙电机注册与反馈

`DMMotor::suspendOutput(disable)` 在同一临界区清除周期帧和待发管理命令，传入 `true` 时用一次失能请求替代原管理命令。进入停发状态时调用一次，保留反馈和读寄存器应答。不会撤回传输层已经取走的帧，不影响 RouterLink 自身的 STOP。后续调用控制或使能接口会重新提交相应命令。

四款电机共享 `SRNOS::Devices::DMMotor`。在启动配置阶段为每台电机显式传入型号、驱动器 CAN ID、反馈 SID、驱动器当前模式及实读的 `PMAX / VMAX / TMAX`。三个量程必须为有限正数，单位依次为 rad、rad/s、N·m。对象保存配置副本，所有反馈换算和 MIT 发送都使用该实例的量程。机构的目标角、限速、允许前馈力矩由应用另外约束。

下面是父项目配置回调中可调用的注册片段。示例假设一台 4340 V1.1 已配置 MIT 模式、ID 1、反馈 SID 0x31 及下列量程。

```cpp
#include "SirinEmbedOS/Devices/Motors/DM/DM.hpp"
using namespace SRNOS::Devices;

static DMMotor joint;
int register_joint() {
    const DMConfig config{DMModel::DM4340V11, 1, 0x31, DMMode::MIT,
                          {12.5f, 10.f, 28.f}};
    return joint.registerCan(SRNOS_CAN_CH_NTFDCAN1, config, 2);
}
```

`registerCan` 和 `unregisterCan` 限启动配置阶段。发送周期和离线超时以毫秒为单位，均须大于零。注册成功返回 0，失败返回负数，失败后可修正配置重试。同一总线上共用反馈 SID 时，各电机 CAN ID 的低四位须可区分。注册后由应用设置工作指令并显式调用 `requestEnable()`。首次设置工作指令前，周期回调不发帧。模式由驱动器固件支持并预先选定，注册不写驱动器寄存器。

| 注册模式 | 设置指令 | CAN 载荷 |
|---|---|---|
| MIT | `setMIT(position_rad, velocity_rad_s, kp, kd, torque_nm)` | 位置 16 位、其余字段 12 位。按实例量程编码，Kp 限 0～500、Kd 限 0～5 |
| PosVel | `setPosVel(position_rad, max_velocity_rad_s)` | 两个小端 float，最大速度取非负值 |
| Velocity | `setVelocity(velocity_rad_s)` | 有符号速度，小端 float，4 字节 |
| ForcePosition | `setForcePosition(position_rad, max_velocity_rad_s, current_fraction)` | 位置 float，速度限 0～100 rad/s，电流比例限 0～1。仅用于支持 0x300 模式的驱动器固件 |

命令 setter 返回 `false` 表示未注册、模式不符、输入非有限或报文与管理指令碰撞等，上一条有效命令继续生效。使能和失能使用紧急队列，Router 接受对应请求后才清除待发标记。标准工作模式与编码量程应与该电机保存的设置一致。型号选择和资料可查[达妙官方选型表](https://raw.githubusercontent.com/dmBots/dmBot/master/2026-Damiao%20Technology-%20Selection%20Guide-2026-10-28.pdf)。

`joint.feedback()` 返回一致的 `DMFeedback`。现场诊断可读无符号原始码、状态高四位及两路温度；控制可读 `position_rad`、`velocity_rad_s`、`torque_nm`、`online` 和 `last_rx_ms`。映射角度保留原始区间，`continuous_position_rad` 累计正反向跨界后的连续角度，单位 rad。默认按完整映射区间 `2 × PMAX` 处理回绕；若实机反馈在每个机械单圈回绕，可在注册时指定 `feedback_period_rad = 6.2831853f`。连续两帧实际位移必须小于半个回绕周期，反馈饱和或中间漏掉整圈时无法从这两帧恢复圈数。首帧和超时后首帧以当前映射角为新基准。默认离线超时 100 ms。

### 本地 DM 位置寄存器

已注册的本地 Classic CAN 电机可在任务中调用 `joint.requestPositionRead(DMPositionRegister::Motor)` 读取 `0x50`，或用 `DMPositionRegister::Output` 读取 `0x51`。请求使用标准帧 `0x7FF`，读命令 `0x33`，软件队列 TTL 为 10 ms。返回 `true` 仅表示入队。每台电机由一个任务发起查询，新请求覆盖上一次的请求与结果。远程通道不支持该调用。

后续周期通过 `const auto reply = joint.positionReply();` 取得快照。等待时 `reply.reg` 为 `DMPositionRegister::None`，收到匹配的首个有限值后包含寄存器、`position_rad` 和收帧时刻 `rx_ms`。应用使用 `SRNOS_TimeMs()` 检查时效，自行处理超时和重试。协议没有事务号，同一轴的同一寄存器应隔开查询。识别到的参数应答不刷新普通反馈、在线状态或连续角。寄存器的零位、回绕和断电保持能力取决于驱动器，SDK 不自动修改圈数。

## C620 接入示例

以下片段在配置阶段注册到 CAN1，每 2 ms 输出一次当前命令，初始命令为零。必须检查注册结果；CAN1 应配置为 Classic，同组电机的发送由 Router 合并。

```cpp
#include "SirinEmbedOS/Devices/Motors/C620/C620.hpp"
static SRNOS::Devices::DJI_C620 motor{1};

int register_motor() { // 由 ApplicationConfigure 调用，不放入全局构造函数
    motor.set_give_cmd(0);
    return SRNOS::Devices::DJI_C620_AttachCan(1, &motor, 2);
}
bool read_motor(SRNOS::Devices::C620State& out) {
    return motor.snapshot(out);
}
```

注册后由 Router 调用反馈、tick 与 poll_tx。业务在自身控制周期检查在线状态、反馈年龄和限幅后，才更新 `set_give_cmd()`；原始命令不等于转速设定值。不同型号的使能/命令语义以对应公共头为准。

模型以 mutex 模拟单核临界区，不能证明板端中断延迟或电机控制行为。
