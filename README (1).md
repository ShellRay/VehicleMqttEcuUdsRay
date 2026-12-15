# Vehicle Diagnostic Gateway (MQTT + ISO-TP/CAN + UDS)

车云诊断网关 demo: 云端通过 MQTT 下发 UDS 请求(JSON) -> 网关用 SocketCAN/ISO-TP
发给 ECU -> 把 ECU 响应(经 ISO-TP 多帧重组)回传云端。整体采用**方案 B: epoll
异步事件循环**, MQTT 回调线程与 CAN 收发互不阻塞。

## 架构

- 云端 --MQTT--> 车端网关(单进程) --SocketCAN/ISO-TP--> ECU
- MQTT: Paho async_client, 回调只入队 + 写 eventfd, 把事件交给主线程。
- CAN/ISO-TP: 内核 SOCK_RAW + CAN_ISOTP, 多帧 FF/FC/CF 由内核重组,
  应用层 recv() 一次拿到完整 UDS 报文; socket 非阻塞交给 epoll。
- UDS: 纯业务层。0x7F xx 0x78(响应挂起)不算最终结果继续等; 单条 ISO-TP 连接
  一次只允许一条在途请求, 其余排队(FIFO + P2 超时, timerfd 100ms 轮询)。

## 事件循环(方案 B)

epoll 同时监听 3 个 fd:
1. CAN ISO-TP fd  -> 有响应就收, 回传 MQTT, 再发队列下一条
2. eventfd        -> MQTT 回调唤醒主线程, 排空 MQTT 队列发请求
3. timerfd(100ms) -> 检查在途请求是否 P2 超时

## 编译

```
sudo modprobe vcan
sudo ip link add dev vcan0 type vcan
sudo ip link set up vcan0

cd vehicle-diagnostic-gateway
mkdir build && cd build
cmake ..
make -j4
```

## 运行

终端1: `mosquitto -v`
终端2: `./vehicle-gateway`   (默认 broker=tcp://localhost:1883 iface=vcan0 tx=0x7E0 rx=0x7E8)
终端3 注入一条 ECU 响应(vcan 回环拿不到对端时用):
```
cansend vcan0 7E8#101462F190575657
cansend vcan0 7E8#215A5A5A5A314B5A
cansend vcan0 7E8#2241573030303030
cansend vcan0 7E8#2331000000000000
```
终端4 云端下发请求:
```
mosquitto_pub -t /vehicle/vin123/diagnostic/request -m '{"sid":"0x22","did":"0xF190"}'
```
订阅响应:
```
mosquitto_sub -t /vehicle/vin123/diagnostic/response
```

## 下发的 JSON 约定
- 读数据:   {"sid":"0x22","did":"0xF190"}
- 写数据:   {"sid":"0x2E","did":"0xF190","data":"5756575A5A..."}
- 会话控制: {"sid":"0x10","subfunction":"0x03"}
- 原始数据: {"sid":"0x31","data":"01FF00"}

## 目录
```
vehicle-diagnostic-gateway/
  CMakeLists.txt
  README.md
  include/  config.h  uds_client.h  can_client.h  mqtt_client.h  gateway.h
  src/      main.cpp  uds_client.cpp can_client.cpp mqtt_client.cpp gateway.cpp
```

## 已知限制 / 待扩展
- vcan0 回环不会把自己发的 0x7E0 请求投给监听 0x7E8 的 socket, 演示需外部注入响应帧。
- 若需命令行自定义 broker/clientId, 把 MqttClient 改为延迟构造(现按默认值在构造期建连)。
- 未接入真实 Seed-Key(0x27)与安全解锁, 可在 uds_client.cpp 扩展。
- CLONE/demo 级: 请求/响应主题固定; 生产可把 responseTopic 放进 JSON 由 cmd.responseTopic 携带。


## 系统架构说明
车联网 UDS 诊断网关（mqttisotpuds）整体架构 —— 调用关系与数据流。

## 一、分层总览
整个项目是一个典型的「云端 ↔ 车端」诊断链路的最小实现，自顶向下分为接入层、编排层、协议层、传输层，外加两个外部对端。

┌──────────────────────────────────────────────────────────────┐
│  外部对端（车外）                                              │
│    • CarErect  —— 模拟手机 App（发 request / 收 response）      │
│    • ecu_sim   —— 模拟 ECU（响应 CAN 诊断请求）                │
└───────────────┬───────────────────────────┬────────────────────┘
│ MQTT (request/response)   │ CAN (vcan0)
▼                           ▼
┌──────────────────────────────────────────────────────────────┐
│  接入层  MqttClient                                            │
│    职责：与 broker 收发字符串                                   │
│    · subscribe  /vehicle/vin123/diagnostic/request             │
│    · publish    /vehicle/vin123/diagnostic/response            │
│    · 回调 onMqttMessage 把 payload 交给编排层                  │
├──────────────────────────────────────────────────────────────┤
│  编排层  Gateway (main.cpp)                                    │
│    职责：把三方串起来，决定调用顺序，不持有业务状态             │
│    · 收到 MQTT 请求 → 调 UdsClient 编解码 → 调 CanClient 收发  │
│    · 把最终结果封装成 JSON 回 publish                         │
├──────────────────────────────────────────────────────────────┤
│  协议层  UdsClient                                             │
│    职责：UDS 协议「编解码工具类」+「一次请求的小状态机」        │
│    · parseCommand   : {"sid":"0x22","did":"0xF190"} → 结构体   │
│    · buildRequest   : 结构体 → UDS 字节流 (22 F1 90)           │
│    · parseResponse  : UDS 字节流 → JSON (ok/type/hex)          │
│    · P2 定时器      : 发请求后等待回包，超时报 uds timeout     │
├──────────────────────────────────────────────────────────────┤
│  传输层  CanClient / ISO-TP                                    │
│    职责：CAN 帧收发与 ISO-TP 分帧                              │
│    · vcan0   tx=0x7E0  rx=0x7E8                               │
│    · 单帧 / 多帧封装，对接 ecu_sim                            │
└──────────────────────────────────────────────────────────────┘
## 二、组件关系图（Mermaid）
graph TD
A["CarErect<br/>(手机App)"] -->|PUBLISH request| B["mosquitto<br/>broker"]
B -->|onMqttMessage| C["MqttClient<br/>接入层"]
C --> D["Gateway<br/>编排层"]
D -->|编解码| E["UdsClient<br/>协议层"]
D -->|CAN 收发| F["CanClient / ISO-TP<br/>传输层"]
F <-->|vcan0| G["ecu_sim<br/>(ECU)"]
E -.状态机: 发请求/等回包/超时.- D
D -->|PUBLISH response| B
B -->|message_arrived| A
## 三、请求-响应数据流（时序）
sequenceDiagram
participant App as CarErect
participant GW as Gateway
participant UDS as UdsClient
participant CAN as CanClient
participant ECU as ecu_sim

    App->>GW: MQTT {sid:"0x22", did:"0xF190"}
    GW->>UDS: parseCommand(json)
    UDS-->>GW: UdsCommand{sid, did}
    GW->>UDS: buildRequest(cmd)
    UDS-->>GW: 22 F1 90
    GW->>CAN: isotp_send(22 F1 90)
    CAN->>ECU: CAN 帧 03 22 F1 90
    ECU-->>CAN: CAN 帧 62 F1 90 57 56...
    CAN-->>GW: 收到响应字节流
    GW->>UDS: parseResponse(bytes)
    UDS-->>GW: {ok:true, type:"positive", hex:"62 F1 90 ..."}
    GW-->>App: MQTT response（原路返回）
    Note over UDS: 全程掐 P2 定时器<br/>超时则返回 uds timeout
## 四、各层职责与定位
层	类 / 模块	类型	记状态？	一句话职责
接入层	MqttClient	基础设施类	连接 / 订阅	与 broker 收发字符串
编排层	Gateway (main)	胶水 / 编排类	否	串起 MQTT、UDS、CAN，决定调用顺序
协议层	UdsClient	带状态的协议类	是（P2 计时、请求配对）	UDS 编解码 + 一次请求状态机
传输层	CanClient / ISO-TP	基础设施类	fd / 分帧缓冲	CAN 帧收发与 ISO-TP 分帧
五、关键设计约定
判断一个类是否「纯工具」：看它要不要记东西。UdsClient 要等回包、掐超时，因此不是无状态纯函数集合，而是带状态的小型协议状态机；Gateway 不记业务数据，只做调度。
MQTT payload 契约：sid、did 必须是带 0x 前缀的字符串（如 "0x22"、"0xF190"）。网关按字符串解析，传成数字会落入未赋值分支，导致 SID 取到内存垃圾值（历史调试中出现的 0xDA 即此因）。
环境一致性：开发期手机 App 与车机网关直连同一个本地 broker；量产时把 broker 换成云端 IoT 平台，仅改 broker 地址与鉴权参数，业务代码结构不变。
本图与正文均按本项目当前组件（mqtt_client / uds_client / can_client / gateway / car_erect / ecu_sim）绘制，可直接粘入 README。

