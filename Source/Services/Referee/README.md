# 裁判系统与 UI

公开入口为 `SirinEmbedOS/Services/Referee/referee.h`；`UI/` 提供编码，`Transmitter/RefereeTransmitter.h` 提供发送。父项目在启动配置声明 Serial 通道和 `referee_port`，使用 [PrototypeBindings](../../../Examples/PrototypeBindings/README.md) 的配置方式；SDK 负责绑定、初始化与接收 worker，应用不重复操作 UART 或调用 Feed/Poll。

裁判通道要求 115200/8N1，并同时启用 RX/TX；系统配置预检和 `SRNOS_RefereeBindChannel` 共用校验。worker 使用 3072 B 栈，默认模块启动预算为 4 KiB，Serial 单独计入一个通道的预算。

共享配置头设置 `SRNOS_REFEREE_STATIC_D1=1` 时，线程栈及控制块占用 3184 B 静态 D1，绑定通道的 TX 队列和互斥锁占用 2216 B 静态 D1。两项从动态启动预算中移除，UART DMA 缓冲仍在 D2。此选项不会选择端口或自动启用协议。

## 按需读取

接收任务是唯一写入者。SDK 在一份 464 B 的状态区里更新 24 类消息，另外用 96 B 保存各消息的接收时刻。任意多个任务都能读取同一字段，无需订阅、分配堆内存或常驻全量快照。每次读取只返回所选消息或组合结果，调用方可以保留自己的返回值。所有读取接口限任务上下文使用。

### C++17

以下片段可放在业务任务的周期函数中。常用字段函数通过所属消息读取，例如 `CurrentHP` 读取 13 B 的 `RobotState`。同时使用多个同帧字段时，直接读取一次该消息。

```cpp
#include <SirinEmbedOS/Services/Referee/Referee.hpp>
namespace Ref = SRNOS::Referee;

void update_status() {
    bool valid;
    const auto hp = Ref::CurrentHP(&valid);
    if (valid) {
        // hp 是本次读取的当前血量，允许为 0。
        (void)hp;
    }
    const auto state = Ref::RobotState(&valid);
    if (valid) {
        // state.robot_id 和 state.chassis_power_limit 来自同一帧。
        (void)state;
    }
}
```

[Referee.hpp](../../../Include/SirinEmbedOS/Services/Referee/Referee.hpp) 为所有消息提供按值读取函数。常用字段还包括 `ChassisPowerLimit()`、`GimbalPowerEnabled()`、`CoolingValue()`、`BufferEnergy()`、`ShooterHeat17mm()` 和 `GameProgress()`。可省略有效性指针，此时无效和实测为零的返回值相同。

### C11

[referee.h](../../../Include/SirinEmbedOS/Services/Referee/referee.h) 提供对应的 `SRNOS_RefereeRead…` 函数。传入输出地址，成功返回 true。输出为空、接收未就绪、离线或目标消息缺失、过期时返回 false，并将非空输出清零。

```c
#include <SirinEmbedOS/Services/Referee/referee.h>

bool read_robot_hp(uint16_t *hp)
{
    SRNOS_RefereeRobotState state;
    if (!hp || !SRNOS_RefereeReadRobotState(&state)) return false;
    *hp = state.current_HP;
    return true;
}
```

### 时效和一致性

- `0x0201` 是在线依据，默认有效期 1000 ms。它失效时所有状态读取均无效。在线时，每类消息再按自己的接收时刻判断有效期。读取不会修改共享区。交互消息 `0x0301` 只保留最近一条，按 `user_data_len` 取最多 112 B。
- 只查时效可用 `Online()`、`RobotStateValid()`、`PowerHeatDataValid()` 或 `MessageValid(SRNOS_REFEREE_CMD_GAME_STATUS)`。C 接口为 `SRNOS_RefereeIsOnline(0)` 和 `SRNOS_RefereeMessageValid(cmd_id)`。前者的超时参数保留且不参与计算。单独检查后消息可能更新，控制逻辑应使用与读数一起返回的有效性。
- 单核 FreeRTOS 下，每次状态读取在临界区内取数和对应时间。两次调用之间可能收到新帧。需要一起使用功率限制和缓冲时，调用 `PowerStatus(&online)` 或 `SRNOS_RefereeReadPowerStatus(&power)`。返回的 12 B 结果包含 `chassis_power_limit`（W）、`buffer_energy`（J）、云台和底盘供电位、`buffer_valid` 及最后一条已接纳消息的 `last_rx_ms`。这两种帧可在不同时刻到达。仅 `0x0202` 失效时，在线状态保持，`buffer_valid` 为 false，缓冲为 0。
- `SRNOS_RefereeReadPowerStatusTimed(&power, &age_ms)` 在同一临界区额外返回 `0x0202` 报文年龄，失效时为 `UINT32_MAX`。相同值的新报文也刷新年龄，其他消息不刷新。允许传入空年龄指针。
- 需要全部消息时可显式调用 `SRNOS_RefereeGetSnapshot(&snapshot)`，调用方提供 464 B 输出。该接口复制整份状态和各消息时刻，再在临界区外清除输出中的过期字段。高频任务优先使用单消息和组合接口。

## 受击与射击事件

`RobotHurt()` 和 `ShootData()` 返回最近一帧。要逐次计数，使用 `0x0206` 和 `0x0207` 共用的事件环。默认 64 槽合计 1280 B，按接收顺序覆盖最早一条。每个读者独立保存一个 4 B 游标，读取不会移除其他读者的记录。事件不随状态超时清除，可按 `rx_tick_ms` 判断年龄。

```c
#include <SirinEmbedOS/Services/Referee/referee.h>

// 每个任务只在启动时初始化一次，若要读取已保留的历史，可将游标值初始化为 0。
void start_events(uint32_t *cursor)
{
    *cursor = SRNOS_RefereeEventCursorNow();
}

void poll_events(uint32_t *cursor, uint32_t *lost)
{
    SRNOS_RefereeEvent event;
    uint32_t dropped;
    // 限制单轮处理量，未读事件留到下一轮。
    for (unsigned i = 0; i < 8; ++i) {
        if (!SRNOS_RefereeEventReadNext(cursor, &event, &dropped)) break;
        *lost += dropped;
        if (event.cmd_id == SRNOS_REFEREE_CMD_ROBOT_HURT) {
            // 使用 event.data.robot_hurt。
        } else {
            // 使用 event.data.shoot_data。
        }
    }
}
```

`SRNOS_RefereeEventCursorNow()` 从此后收到的事件开始。若游标落后超过容量，下一次成功读取返回最早保留的事件，`dropped` 给出本次跳过的条数。该值与串口溢出计数独立。

## 发送和任务约束

UI 布局、刷新频率和接收目标由应用决定。`SRNOS_RefereeTxWrite()`、`WriteStr()`、`Transmit()` 将数据复制到 Serial 队列；timeout 单位为毫秒，支持 `SRNOS_NO_WAIT`/`SRNOS_WAIT_FOREVER`。期限包含锁竞争和入队，成功表示复制接纳，不代表 UART 线发送完成。调用者缓冲在成功返回后可复用；阻塞发送只允许任务上下文，实时回调应使用有限等待。

发送通路随 SDK 的裁判串口绑定完成初始化，不需要单独的 TX 初始化调用；`SRNOS_RefereeTxSend()` 为零等待提交。

`SRNOS_Referee` 为优先级 47、3072 B 栈，低于 CAN1/2/3 与 IMU/INS，接收采用托管单轮与相对等待，无独立 TX 线程。普通等待不计入循环统计，处理内阻塞、抢占和中断计入墙钟。

## 诊断

使用 `SRNOS_RefereeReceiverReady()` 检查接收装配，`SRNOS_RefereeIsOnline(0)` 检查近期机器人状态帧，`SRNOS_RefereeGetOverflowCnt()` 检查溢出；匹配 ELF 的 Debug Watch 可辅助定位 CRC/发送队列。主机编译和结构断言不能证明实际裁判链路或 UI 显示。修改与验证记录见 [CHANGELOG](CHANGELOG.md)。
