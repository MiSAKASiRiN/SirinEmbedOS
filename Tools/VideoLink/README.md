# VideoLink 主机诊断

`vt13_protocol.py` 用于 VT13 的 USB Protocol CDC 接收与 SDK SRVL Ping 双向测量。默认只接收；显式设置 `--ping-rate` 后才发送固定的 SRVL v1 Ping。工具不发送键鼠、任意业务载荷、电机控制、视频关键帧或信道命令，不打开 Debug CDC、视频接口或 MCU 调试探针。

## 依赖与端口

使用 Python 3.10+、`pyserial` 和独立维护的 DJIC5 `VT_Link_Development_Kit`。通过 `--vtlink-root` 指定包含 `vtlink/__init__.py` 的目录；工具直接复用该库的 DUML、A5 与 AA/type-2 编解码，不复制或分发第三方实现。当前使用其 `DumlParser`、`UplinkDecoder`、`vt13_custom` 接口。

必须明确传入 `--port`，工具不自动选设备。VT13 Protocol CDC 为 Control interface 2 / Data interface 3；macOS 通常显示 Data 接口号，其他系统可能显示 Control 接口号。Debug 的接口 4/5 不能替代 Protocol。按实际 USB 枚举核对端口，避免同一端口被其他客户端同时持有。

端口使用 961200 baud、8N1、无流控；在打开前设置 DTR/RTS 为 false。POSIX 使用 pyserial 的独占选项。打开串口会配置 CDC 状态，不是完全无副作用的 USB 观察。一个进程持有一个端口，独立 reader 持续接收；Ping 写入与读取分离，串口读写均有超时，不自动重连或重发。

## 用法

以下命令从 SDK 根目录执行，将占位路径替换为已核对的库与 Protocol 端口。输出目录须已经存在。

```sh
python3 -m pip install pyserial

# 默认只接收 30 秒，零 payload 写入。
python3 Tools/VideoLink/vt13_protocol.py \
  --vtlink-root /path/to/VT_Link_Development_Kit \
  --port /dev/cu.PROTOCOL \
  --duration 30 --report build/vt13-receive.json

# 持续保持 Protocol 打开并接收，直到 Ctrl-C；不发送 payload。
python3 Tools/VideoLink/vt13_protocol.py \
  --vtlink-root /path/to/VT_Link_Development_Kit \
  --port /dev/cu.PROTOCOL --duration 0

# 每秒一次 SDK Ping，并保存增量事件。
python3 Tools/VideoLink/vt13_protocol.py \
  --vtlink-root /path/to/VT_Link_Development_Kit \
  --port /dev/cu.PROTOCOL \
  --duration 30 --ping-rate 1 --ping-timeout 3 \
  --report build/vt13-ping.json --jsonl build/vt13-ping.jsonl
```

`--duration` 默认 30 秒，显式设为 0 时持续运行至 Ctrl-C，不接受负数或无穷值。持续模式一直占用已选 Protocol 端口，不设置自动关闭时刻；退出会关闭端口，此前与端口关闭相关的 RC 间歇可能重新出现。该模式不注册后台服务、开机启动或定时任务。

`--ping-rate` 默认 0，允许 0～40 Hz，建议测量使用 1 Hz。SDK VideoLink 的 50 Hz 发送额度由遥测与 ACK 共用，工具的频率上限不是应答吞吐保证。最多保留八项待应答请求；满时跳过发送并计数。有明确时长时，最后一个 `--ping-timeout` 时段只接收应答，所以启用 Ping 时非零总时长必须大于超时；持续模式没有末尾等待阶段，停止时尚未匹配的请求保留在报告中。未应答请求不自动重发。

SDK 在 VideoLink 服务内处理 `SRVL` / version 1 / operation `0x81`：主机的 30 B 请求经 A5/0311 与 DUML 09/63 下行，300 B SRVL type 3 ACK 经 A5/0310 与 DUML 09/62 返回。此请求不进入应用的 Message/Input 控制回调。接收端还须具备实际可用的 VideoLink 双向接线、服务配置与传输路径，端口打开本身不能证明 MCU 已收到请求。[SDK 服务合同](../../Source/Services/VideoLink/README.md)

## 生成 0311 下行

Python 调用 `downlink_packet(kit, payload, a5_sequence=0, transport_sequence=0, timestamp_ms=0)` 返回完整 DUML 字节串，不打开端口。kit 由 `load_vtlink(root)` 加载。载荷必须恰好 30 或 60 字节。60 B 使用 vtlink 1.0 的 protocol 模块构造 A5、AA/type-2、DUML 三级封装。调用方自行维护序号、时间戳及最高 75 Hz 发送频率。命令行仍只发送 30 B 的 SRVL v1 Ping。

## 输出与测量边界

最终 JSON 总是输出至 stdout，`--report` 可另存文件；`--jsonl` 记录监视报文、Ping 写入、ACK 与超时。报告包括 RX/TX 字节、有效 DUML/A5 数、错误字节、待应答 ID、完整匹配数、超时与 RTT 的样本数/最小/最大/均值。零次匹配不会显示为双向成功。

ACK 必须来自 DUML `77 → AA / 09/62`，通过 DUML/A5 CRC，具有完整 300 B 布局、合法保留零字段，并逐字节匹配当前待应答请求的全部 30 B。重复、超时后的旧 ACK、仅 ID 相同但内容不同的报文均不计为成功。背景 AA 冗余/FEC 封装单独计数，不作为 SRVL ACK 或传输丢包。`3F/F6` 监视报文保留原始字节与 16 位字值；不同设备固件存在布局差异，工具不从未知字段推断 RC 速率或丢包。

RTT 使用同一主机的单调时钟，从写入开始前到收到完整 ACK 字节，包含主机调度以及实际路径中的 USB、无线、UART、FDCAN 和 MCU 服务处理；不是单向传输时延，也不是硬延迟上界。独立窗口的两端计数不能直接相减认定丢包。

Protocol CDC 保持打开与部分设备/主机组合的 RC 连续性有关；“应用必须持续 read”不是已证明的通用条件。工具持续读取是为了接收诊断与应答，不能据此断言设备内部的 USB 背压机制。没有 ACK、没有监视报文、RC 是否连续和 SDK Input 是否在线分别是不同事实。

退出码：0 表示采集正常结束；启用 Ping 时还要求至少一次发送且全部已发送 Ping 完整匹配。1 表示依赖、文件或串口错误；2 表示采集结束但 Ping 未全部匹配；130 表示用户中断。超时不能单独定位哪一段链路丢失或阻塞。

## 复用编解码

导入模块不加载串口库、不打开设备。需要组合其他采集器时，先调用 `load_vtlink(path)`，再使用 `Observer(kit)`、`ping_request(id)`、`ping_packet(kit, id, transport_sequence, milliseconds)`。Observer 的 `expect(payload, sent_at)`、`feed(data, received_at)`、`expire(now, timeout)` 和 `summary()` 必须由调用者串行化，时间参数统一使用主机单调秒。

`run_session(port, kit, ...)` 接受由调用者已确认身份并独占打开的串口，要求有限的 read/write timeout；只管理 reader 和诊断请求，不关闭调用者的串口。`duration=0` 持续至 Ctrl-C 或调用者设置 `stop_event`，调用者负责最后关闭。该入口也可接收内存端口用于离线验证。
