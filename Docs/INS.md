# INS 服务合同

INS 是 SDK 默认服务，默认采集 BMI088、LSM6DS3、LIS2MDL、SPA06。两个六轴共同驱动一个 Mahony 状态；磁力计与气压计仅发布测量，不参与航向/高度解算。支持用户提供的双 IMU 校准值保存、启动加载与校正；支持手动触发的任意姿态静止陀螺零偏校准；多姿态加速度和动态陀螺比例校准依赖外部采样与解算流程。公开 SDK 提供校准系数的保存与应用，转台专用固件和 Studio 插件另行维护。当前 INS 输出姿态，未提供速度或位置积分。温控仅提供恒温加热，不提供传感器温度误差曲线补偿。

应用统一使用本页公共 INS 接口，不选择 legacy 融合或独立温控实现。quaternion EKF 数学组件和外置 OMX IMU CAN 协议适配属于独立能力，不参与本服务。

## 配置和读取

```c
#include "SirinEmbedOS/Kernel/System.h"
#include "SirinEmbedOS/Services/INS.h"

void SRNOS_ApplicationConfigure(SRNOS_SystemConfig *c) {
    c->sensors.heater_enabled = true;      // 默认 true
    c->sensors.heater_target_c = 60.0f;    // 默认 60，允许 20..75 °C
    c->ins.wait_for_thermal_ready = true;
    c->ins.lsm_yaw_weight = 0.5f;
    c->ins.lsm_static_gyro_limit_rad_s = 0.10f;
    c->ins.board_to_robot_wxyz[0] = 1;     // 默认单位四元数
    c->ins.board_to_robot_wxyz[1] = 0;
    c->ins.board_to_robot_wxyz[2] = 0;
    c->ins.board_to_robot_wxyz[3] = 0;
}

void controller_cycle(void) {
    SRNOS_INSAttitude a;
    SRNOS_INSGetAttitude(&a);
    if (!(a.flags & SRNOS_INS_VALID)) return; // 应用自行决定失效安全行为
    // 比较 a.sequence 识别新姿态；epoch 改变表示参考航向重新建立。
}
```

| 启动字段 | 默认值 | 含义 |
|---|---|---|
| `ins.wait_for_thermal_ready` | `true` | 关闭后加热与低动态观测并行。温度未就绪仍报告 THERMAL_PENDING，不产生等待超时。 |
| `ins.lsm_yaw_weight` | `0.5f` | 有限值 0 到 1。初始姿态建立后，对世界竖直方向的角速度投影指定 LSM6DS3 权重，BMI088 权重为其补数。单路工作时完全使用可用传感器。 |
| `ins.lsm_static_gyro_limit_rad_s` | `0.10f` | 有限值 0.001 到 1 rad/s，仅改变 LSM6DS3 手动静态校准的原始单轴角速度上限。BMI088 和姿态启动静止判据保持原值。 |

启动时校验这些字段并冻结配置。安装四元数必须有限且范数非零，目标温度不能为 NaN/Inf 或超出范围。INS 开启时 BMI/LSM 采样周期均为 1 ms；应用不能运行时改变安装旋转、ODR、温控目标或通过 SirinLink 写这些配置。仅需原始采样时设置 `ins.enabled=false`，仍使用同一个 INS/温控 worker；该开关不取消 worker 或静态缓冲，资源变化应以最终 map 和任务创建配置核对。

`SRNOS_INSGetSnapshot` 返回姿态、四路测量与状态的统一副本；`SRNOS_INSGetAttitude` 只复制高频姿态；`SRNOS_INSGetStatus` 在初始化阶段也可调用。均限任务上下文，返回 true 仅表示输出指针有效。多个消费者独立读取，不消费数据、不返回内部指针。复制使用短 IRQ 临界区；`max_copy_us` 包含复制及新鲜度检查的最大耗时，须结合板测判断。

旧数值在失效时保留时间，姿态清 VALID；快照 getter 也检查服务是否超过 5 ms 未更新。姿态序号仅在有效发布时递增，环境测量保持各自序号和采集时间。读取整体一致不代表四个器件同步采样。

## 通过 FDCAN Router 读取融合姿态

主控在 `ApplicationConfigure` 或 `bind_channels` 中先成功声明 MASTER CAN RouterLink，然后调用：

```c
const SRNOS_INSRemoteConfig remote_ins = { .period_ms = 2, .max_age_ms = 5 };
bool accepted = SRNOS_INSConfigureRemote(&remote_ins); /* 检查结果 */
```

这是启动集成片段；完整总线、链路独占与资源映射配置见 [FDCAN Router](FDCANRouter.md)。`period_ms` 为 1～10，`max_age_ms` 为 `period_ms`～50。相同请求在冻结前幂等，修改请求或冻结后再调用失败。Router 通过其正常 `ins.enabled` 开启本地融合，自动声明固定姿态流能力；主控请求参与启动描述与冻结映射，仅在 READY 后传输。请求不会改变主控自己的 INS、采样、温控配置。

业务用 `SRNOS_INSGetAttitudeFrom(SRNOS_INS_SOURCE_ROUTER, &a)` 取得与本地相同的 `SRNOS_INSAttitude`，每次读取先检查 `a.flags & SRNOS_INS_VALID`。`SRNOS_INS_SOURCE_LOCAL` 等同原 `GetAttitude`；原 `GetSnapshot/GetStatus` 始终返回本地完整服务，不能用它们观察远端原始传感器或加热器。远端状态使用 `SRNOS_INSGetRemoteStatus()`。

| 字段或行为 | 远端合同 |
|---|---|
| 四元数、欧拉角、比力、角速度、权重 | 源 float32 位模式原样传输，保持 Router 已应用的安装旋转和机器人坐标；主控本地安装旋转不再次应用 |
| sequence、input_sequence、input_age_us、来源/新样本掩码及标记 | 保留 Router 原值；输入年龄仍表示源融合时的输入年龄，并非主控当前总年龄 |
| attitude_us / published_us | 已同步链路估计的主控 TimeUs 域；无法映射时为 0 并清 VALID。原 Router 64 位时间存于 RemoteStatus |
| epoch | 主控代理值；新 session 或源 epoch 改变时递增，原 source_epoch 另存。断链期间数值可保留但 VALID 立即清除 |
| 新鲜度 | 源时间有序，融合至发布间隔及当前估计年龄均不大于 max_age；无法同步、明显未来或过期均无效。未来差同时不超过链路 uncertainty 和 max_age 时钳制到本地接收时间并计数 |
| phase | 来自同一次本地原子捕获；主控过期时把运行/降级显示为 OFFLINE，不合成温控/原始传感器状态 |
| 丢样及失效 | 周期捕获最新一致数据，sequence 跳跃可见。源 sequence 不变也传播 VALID 撤销；调用方不能只在新 sequence 时检查有效性 |

链路的时差和不确定度是软件估计，不是硬件同步或严格延迟上界。低 32 位时间换算只用于有界短寿命传输，原 64 位时间仍保留用于诊断。接收 getter 会按当前本地时间再次判断年龄；仅曾收到一条有效记录不足以保证现在有效。

RemoteStatus 提供 configured、最新包 clock_synchronized、当前 valid、phase、代理 epoch、源 epoch/sequence、session/generation、原始双时间、接收时间、age_us、uncertainty_us、packet_crc 和完整接收/拒绝/reset/时间钳制计数。`age_us=UINT32_MAX` 表示无法计算；源数值和诊断可能保留至下一记录，但有效性必须单独检查。`packet_crc` 是原始 104 B 正文的 CRC-32/ISO-HDLC，可与 Router 同一传输 token 的 RouterLink StreamStatus 对照，不能比较两个任意时刻的本地序号或 CRC 来判定误码。

记录采用固定 little-endian 编码，完整保留 Attitude 全部字段并附带 phase：sequence/epoch/flags/masks/phase 和双 64 位时间、输入序号/年龄、权重共 52 B，四元数/欧拉角/加速度/角速度共 52 B。当前 flags 使用 16 位线字段，仅接受目前定义的 10 个标记；未知位拒绝编码和解码，不能静默截断。两个 FD64 帧共用独立传输 token；完整且会话有效才发布，不把两次姿态的分片混合。2 ms 周期的 INS 正文为 52 kB/s、FD 载荷为 64 kB/s；实际总线占用还包含帧头、仲裁、CRC、位填充与其他业务。桥复用已有 RouterLink worker，不改变融合周期、不新增线程/heap/逐样本队列；最终静态内存、栈高水位和混合负载带宽须结合固件 map 与双板运行验证。

## 坐标和单位

板体系与机器人系均为右手 X 前、Y 左、Z 上。水平静止时物理重力为 −Z，加速度计比力为 +Z。固定板内旋转在私有 `Board/Support/Devices/sensor_frames.c` 中实现，应用没有覆盖入口：

| 器件 | 传感器到板体系 |
|---|---|
| BMI088 | `(x,-y,-z)` |
| LSM6DS3、LIS2MDL | `(y,-x,z)` |
| SPA06 | 标量 |

随后应用冻结的 `board_to_robot_wxyz` 将板系向量旋转到机器人系。Sensors API 和 `0x0100/0x0101` 遥测始终保持传感器轴向；INS 的 SI 向量是机器人系，但其中整数原始计数仍保持器件轴向，避免伪造原始数据。

姿态为 Hamilton `[w,x,y,z]`、机器人到世界的主动旋转；世界 Z 向上，初始 yaw=0，仅为相对航向。欧拉角 `[roll,pitch,yaw]` 使用 `Rz(yaw) Ry(pitch) Rx(roll)`，单位 rad；pitch 接近 ±π/2 时欧拉角有奇异性，控制优先使用四元数。四元数在连续运行期间选择与前一发布点积为正的符号；全部六轴失效后重新建立航向会增加 epoch。

加速度单位 m/s²，包含重力对应的比力；角速度 rad/s，磁场 µT，压力 Pa，温度 °C。采集时间是 DWT 主控事务起止时间，不是芯片内部精确采样时间。有效校准记录在启动后应用；参与融合的任一源无有效记录时报告 `UNCALIBRATED`，`RELATIVE_HEADING` 始终保留。gyro-only 校准记录有效不表示完成加速度多姿态标定。

## 输入、调度和启动

独立 INS/温控 worker 为 Realtime / 48、3 KiB、1 ms，只读取传感器快照，不访问总线。BMI 在 DMA 完成通知后由采样线程于当前周期发布。共享 SPI4 dispatcher 为 Realtime1 / 49，BMI/LSM/INS 为 Realtime / 48，CAN4 为 High7 / 47，环境 worker 为 Normal / 24。运行循环不分配内存、不打印、不等待 USB；使用 DWT 实际 dt，每次只推进一次，不追赶补算。

- 两路 READY、加速度和角速度完整且有限、年龄 ≤2 ms、结束时间差 ≤1 ms，按权重合成输入。稳定双路的加速度和水平角速度等权，竖直角速度使用配置权重。`weights` 保留基础融合权重。
- 对齐不满足时选择最新合格单路，不等待另一颗；来源/权重、输入序号/年龄、TIME_SKEW/SINGLE/PREDICTED 在姿态中公开。
- 无新观测时最多用健康输入的最近角速度预测至 5 ms，不重复修正旧加速度；超过 5 ms 撤销姿态有效性。
- 第二路恢复必须连续健康 100 ms，随后 100 ms 内平滑恢复到配置权重，不重置四元数。双路、单路、预测、缺样、恢复、周期/执行耗时和截止期错过都有计数。
- Mahony 基础 Kp=1、Ki=0，保留三维重力叉乘。加速度模长 0.9..1.1 g 权重满，0.7/1.3 g 外归零；角速度按现有 5..80°/s 区间衰减。不增加输入滤波或自动零偏校准。

流程为探测 → 温稳等待 → 低动态观测 → 收敛 → 正常/降级。Application、USB 和通信不等待 INS 温稳。

1. 启动 3 秒内必须获得至少一颗有效完整六轴，否则 PWM 归零并 Panic；单颗缺失、磁力计/气压计缺失不阻止 INS 上线。
2. 默认从首次可用六轴开始等待温稳：当前反馈目标 ±0.25°C 连续 5 秒；关闭加热或将 `ins.wait_for_thermal_ready` 设为 `false` 可跳过等待。等待达到 60 秒则继续观测，保留温度未就绪/超时标记，加热继续。
3. 连续 0.5 秒低动态窗口求平均重力：模长 0.9..1.1 g、角速度模长 <5°/s、加速度波动 RMS <0.03 g、角速度波动 RMS <0.5°/s；两者均按三轴分量整体 RMS `sqrt((varX+varY+varZ)/3)` 计算。无合格窗口就等待，不强制发布。
4. 用重力建立初始姿态，继续融合至少 2 秒且末尾至少 0.2 秒低动态，才设置 VALID。
5. 运行温度变化仅更新降级状态，不重置姿态。全部六轴失效立即撤销 VALID/停止加热，传感器各自重试；恢复后增加 epoch 并重新观察收敛。服务超过 5 ms 未执行也重新收敛，避免把长间隔当正常积分。

## 温控

PWM 仅由 INS worker 持有；不再依赖 BMI 的初始化或重试。反馈优先 LSM，失效时用 BMI，LSM 恢复连续健康 100 ms 后切回（BMI 不可用时直接使用有效 LSM）。温度作用于实际来源，不补上推测的两芯片温差。来源变化重置温稳计时，不让已运行的姿态重新等待温稳。

- 反馈低于目标 −10°C：立即 100% PWM，绕过缓升。
- 目标附近：位置 PI 40/2/0，输出 0..500，积分 0..350，普通变化限速 25 输出单位/秒；全功率使用输出跟踪与反积分饱和，进入 PI 不突然跳变。
- 任一健康六轴温度 ≥80°C：立即关 PWM，记录来源位与保护次数；姿态仍可继续。
- 触发过温的器件必须重新有效，并且所有有效六轴均 <75°C 连续 5 秒，才能自动解除。反馈再连续健康 100 ms 后重启调节。HAL/PWM 硬故障保持关闭。
- 全部温度过期、无效或控制时间异常时关 PWM；恢复需连续健康反馈。温度使用 ≤5 ms 的完整六轴样本，不读取旧值加热。

该保护由运行中的任务执行，调试暂停 CPU 时不会继续闭环。过温路径可用主机注入检查，不以人为把实板升至 80°C 作为默认测试方法。长期热场、环境变化和传感器误差需要各自测量，恒温不等于温度误差已校准。

## 遥测

使用启用了正式 INS 和 SirinLink 的应用固件，并按 [主机工具说明](../Tools/SirinLink/README.md) 准备 Python 环境：

```sh
build/sirinlink-venv/bin/python Tools/SirinLink/imu_telemetry.py \
  --port CDC1_PATH --streams ins mag pressure --duration 600
```

将 `CDC1_PATH` 换成实际 CDC1。加上 `bmi lsm` 可同时订阅原始流；`--json` 输出机器可读状态。未就绪时无姿态事件，状态查询仍报告进度。INS 默认注册五条流，应用可附加 SirinLink setup 和样本观察回调。

关闭融合不取消传感器或统一温控 worker；应用必须显式配置加热与参数加载。IMU 校准由独立 Storage 启动路径加载，失败继续采样和融合并标记 UNCALIBRATED/DEGRADED。
