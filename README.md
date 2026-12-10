# 搜救织网签 · LoRa 端云协同智能搜救系统

> **平时是工牌，出事是求救器。**
> 一块 62 × 54 mm、可以天天别在胸前的工牌，内置 GPS/北斗 + 三轴加速度 + 温湿度 + 433 MHz LoRa，
> 跌倒昏迷自动报警、长按 3 秒手动 SOS、求救信号由周围节点自动接力，
> 经 4G 网关送到网页指挥舱与 AI 语音助手。
>
> 🎬 [**观看项目演示视频**](docs/media/00-项目演示.mp4)　|　📐 [制板文件](hardware/gerber/)　|　📄 [设计文档](docs/design.md)

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)
![ESP-IDF](https://img.shields.io/badge/ESP--IDF-v5.x-red)
![MCU](https://img.shields.io/badge/MCU-ESP32--S3-green)
![LoRa](https://img.shields.io/badge/LoRa-433MHz-orange)

> **English** — *Rescue Mesh Badge*: a badge-sized ESP32-S3 wearable that works as an ordinary staff ID in daily life and as an emergency beacon when things go wrong. It carries GPS/BeiDou, a 3-axis accelerometer, a temp/humidity sensor and a 433 MHz SX1268 LoRa radio. Fall-then-immobility triggers an SOS automatically; a 3-second long press does it manually. Every node that receives a *new* SOS re-broadcasts it three times at 5 s intervals, so the message floods outwards without any pre-planned routing. A base station forwards frames over a Cat.1 4G DTU to a small Python command center (TCP 8001 / HTTP 8000) with a live dashboard, and exposes an MCP tool so an AI voice assistant can answer "is anyone in danger right now?".

---

## 目录

- [为什么做成工牌](#为什么做成工牌)
- [系统架构](#系统架构)
- [功能清单与实现状态](#功能清单与实现状态)
- [仓库结构](#仓库结构)
- [硬件组成与引脚](#硬件组成与引脚)
- [快速开始](#快速开始)
- [通信协议](#通信协议)
- [关键算法](#关键算法)
- [蜂窝链路：修复了什么，还差什么](#蜂窝链路修复了什么还差什么)
- [复刻指南与注意事项](#复刻指南与注意事项)
- [优点与局限](#优点与局限)
- [实测记录与性能说明](#实测记录与性能说明)
- [图片与视频](#图片与视频)
- [路线图](#路线图)
- [贡献](#贡献)
- [许可证](#许可证)
- [致谢](#致谢)

---

## 为什么做成工牌

应急设备最大的问题不是技术，而是**没人愿意天天带着它**。专业对讲机、卫星信标、个人定位器，
平时用不上、带着累赘，真出事时往往躺在抽屉里。

所以本项目的第一设计目标是**让应急能力寄生在日常必需品上**：

| 维度 | 纯应急设备的困境 | 工牌形态带来的改变 |
| --- | --- | --- |
| 携带率 | 出门才带，多数时候不带 | 上班必须戴，天天在身上 |
| 充电习惯 | 想起来才充 | 和工牌一起放进充电座/工位 |
| 心理负担 | 「我在防着出事」 | 「这就是我的工牌」，无感 |
| 部署成本 | 单独采购、单独培训 | 企业本来就要发工牌，顺手替换 |
| 覆盖密度 | 只有搜救队有 | 一个厂区/校园的人都是潜在中继节点 |

**「只要发生危险时有更多人在带，就有更多被找到的概率」**——这是整套设计的出发点。
节点数量直接决定 LoRa 洪泛接力的覆盖范围，而工牌形态是把「节点数量」做上去的唯一现实路径。

配套的设计取向（部分尚未实现，见下一节）：

- **工牌卡**：外壳可贴 RFID/NFC 卡片的贴片，兼作门禁卡与考勤打卡（构想）
- **身份即节点 ID**：`NODE_ID` 直接用工号/姓名缩写，指挥端看到的就是「谁在求救」
- **被动携带**：除了 SOS 按键，不需要任何主动操作

## 系统架构

```
                    ┌──────────── 佩戴式节点 (ESP32-S3) ────────────┐
   GPS/北斗 ──UART1──►│                                              │
   LIS2DW12  ─I2C0──►│  FreeRTOS: gps_task / accel_logic_task        │
   SHTC3     ─I2C0──►│            lora_rx_task / tx_task             │──Wi-Fi AP──► 手机本地页面
   BOOT 按键 ─GPIO0──►│                                              │
                    └───┬──────────┬───────────────┬──────────────┘
                  SPI2  │          │ GPIO          │
                        ▼          ▼               ▼
                 SX1268 (433MHz)  LED 状态      (调试串口)
                        │
                  PE4259 射频开关 ──► 天线
                        │
              ══════ 433 MHz LoRa 私有网络 (SyncWord 0x1424) ══════
                        │
                    ┌───▼──────── 基站 (ESP32-S3) ────────┐
                    │  LoRa 汇聚 → UART2 115200            │
                    │  自身 GNSS 定位（用于基站位置显示）      │
                    └───────────────┬─────────────────────┘
                                    ▼
                              4G DTU (Cat.1)
                                    │ TCP
                                    ▼
                    ┌──────── PC 端指挥中心 (Python) ────────┐
                    │ TCP 8001 收 DTU 数据                  │
                    │ HTTP 8000 提供网页 + /api/data        │
                    │ MCP 工具 → 小智 AI 语音查询            │
                    └──────────────────────────────────────┘
```

数据帧是一条**极简 CSV**：`ID,纬度,经度,海拔,速度,本地时间,SOS`。
所有节点、基站、服务端都按字段位置解析，把 LoRa 空口开销压到最小。

## 功能清单与实现状态

> ⚠️ 这一节是**诚实的现状表**。开源项目最怕「文档写得很猛、代码里没有」，
> 所以把「已经跑通的」和「只是设计构想」严格分开，复刻者按图索骥不会被坑。

### ✅ 已实现并有实测

| 能力 | 代码位置 | 说明 |
| --- | --- | --- |
| GPS/北斗定位与坐标校正 | `firmware/node/main/main.c` `parse_nmea_sentence()` | GGA/RMC 双语句解析，`DDMM.MMMMM` → 十进制度，空字段正确处理 |
| 多级滤波 | 同上 | 海拔 3 阶滑动平均；经纬度 EMA(α=0.3)；速度 EMA(α=0.2)+1.5 km/h 静止死区 |
| 撞击 + 静止跌倒判决 | `accel_logic_task()` | 撞击 → 1 s 缓冲 → 5 s 静止观察 → 触发 SOS；期间有动作则撤销 |
| 手动 SOS | 同上 | 长按 BOOT 键 3 s（GPIO0，10 Hz 采样 30 次） |
| SOS 洪泛接力 | `lora_rx_task()` + `tx_task()` + `relay_queue` | 首次收到某人 SOS → 入队 5 s×3 次转发；按 ID 去重 |
| 自适应上报节流 | `tx_task()` | 常规 10 s / SOS 5 s |
| 私有 LoRa 网络 | `lora_sx1268.c` | SF12/BW125/CR4-5/LDRO，SyncWord 强制 0x1424 |
| 射频开关双保险 | `lora_sx1268.c` | DIO2 自动 + TXEN/RXEN(GPIO47/13) 手动冗余，发完立刻拉低保护功放 |
| 硬件自检 | `lora_sx1268_init()` | 读 SyncWord 寄存器 0x0740，失败时串口打印中文排障指引 |
| 节点本地可视化 | `web_page.h` + `wifi_web_server.c` | Wi-Fi AP `PCB1` + HTTP，内嵌雷达/轨迹/日志页面，`/api/data` 轮询 |
| 4G 回传 + 可靠链路 | `firmware/base_station/main/main.c` | 队列化发送、ACK 待确认表、3 s×3 重传、30 s 心跳、链路状态字段（v2） |
| 指挥中心 | `server/server.py` | TCP 8001 / HTTP 8000，按行分帧、`(ID,SEQ)` 去重、回 ACK、帧落盘、`/api/health` 链路健康 |
| 一键部署 | `server/start_system.py` | 拉起服务 + cpolar 隧道 + 自动解析公网 IP/端口打印给 DTU |
| AI 语音查询 | `server/mcp_sos.py` + `mcp_pipe.py` | MCP 工具 `check_sos_status`，区分「正在求救」与「刚脱险」 |
| 温湿度采集与上云 | `shtc3_read_temp_hum()` + 协议 v2 | SHTC3 数据已进 CSV 帧末尾，云端 `nodes[id].temp/hum` 可查（v2 新增） |
| 送达双向确认 | `handle_ack_frame()` / `air_tx_task()` | 服务端 ACK → 基站 LoRa 广播 → 节点停止接力、闪灯提示（v2 新增） |
| 失联检测 | `server/server.py` + `mcp_sos.py` | 超过 60 s 没上报即标记 `online=false` 并写入 `offline_nodes`，语音查询也会报「某人已失联」 |

### 🟡 部分实现（有硬件/有代码，但链路不通）

| 能力 | 现状 | 差什么 |
| --- | --- | --- |
| 体温判活 | 温度已随帧上云（v2），云端可查每人当前温度 | **判据算法没做**：「体温≈环境温度」需要贴皮肤测温、环境温度基线、持续时长，且误判代价极高，建议只做「疑似失能」降级提示 |

### ⬜ 设计构想（代码里还没有）

| 设定 | 说明 | 落地需要 |
| --- | --- | --- |
| RFID / NFC 工牌打卡 | 外壳贴卡贴，兼作门禁与考勤 | 加 13.56 MHz 读卡（RC522/PN532）或 UHF，与 ESP32-S3 共用 I2C/SPI |
| LDR 环境光 | 检测「被掩埋/黑暗」，作为危险判据之一 | 加光敏电阻到 ADC，阈值标定 |
| 陀螺仪航位推算 | 无卫星信号时用加速度+陀螺估算大概运动轨迹 | 现只有 LIS2DW12 加速度计，**没有陀螺仪**；需换/加 6 轴（如 ICM42688、MPU6050），并做步数+步长+零速修正 |
| 电子墨水工牌 | 显示姓名/工号/二维码，提升「愿意天天戴」 | 加墨水屏（SPI），重画功耗低 |

## 仓库结构

```
.
├── firmware/
│   ├── node/                  # 佩戴式节点固件（独立 ESP-IDF 工程）
│   │   ├── main/main.c        # 任务划分、NMEA 解析、滤波、跌倒判决、SOS 接力
│   │   ├── main/lora_sx1268.c # SX1268 寄存器级驱动（SPI2 裸寄存器，未用现成库）
│   │   ├── main/wifi_web_server.c  # Wi-Fi AP + HTTP Server + /api/data
│   │   └── main/web_page.h    # 内嵌进固件的本地前端页面
│   └── base_station/          # 基站固件（独立 ESP-IDF 工程）：LoRa 汇聚 + 4G DTU 透传
├── hardware/
│   ├── README.md              # 制板说明、打样参数、制造注意事项
│   └── gerber/
│       └── Gerber_PCB1_2026-12-10.zip   # 62×54 mm 两层板整包 Gerber（含钻孔/钢网/飞针数据）
├── server/                    # PC 端指挥中心（Python 3.9+，主链路只用标准库）
│   ├── server.py              # TCP 8001 收 DTU / HTTP 8000 出网页与 API / 分帧 / 去重 / ACK
│   ├── start_system.py        # 一键启动 + 内网穿透 + 打印 DTU 配置
│   ├── simulate_dtu.py        # DTU 模拟器：没有硬件也能验证整条链路
│   ├── test_server_protocol.py# 协议回归测试（分帧/去重/ACK/心跳/异常帧/落盘）
│   ├── mcp_sos.py             # MCP 工具：SOS 状态查询
│   ├── mcp_pipe.py            # MCP stdio ↔ WebSocket 桥接（小智接入）
│   ├── templates/index.html   # 网页救援指挥舱
│   └── .env.example           # 凭据模板（真实 .env 不入库）
├── dashboard/                 # 基站监控大屏（早期 MQTT 版，实验性，见其 README）
├── docs/
│   ├── design.md / design.docx  # 完整设计文档（需求/创新/实现/成本/复刻映射）
│   ├── base-station.docx        # 基站说明
│   ├── 4G-DTU-C100m.pdf         # Cat.1 DTU 手册
│   └── media/                   # 演示视频（4 个 mp4，约 84 MB；实拍图请放 docs/images/）
├── LICENSE                    # GPL-3.0
└── README.md
```

## 硬件组成与引脚

### 器件清单（核心部分）

| 模块 | 型号 | 作用 |
| --- | --- | --- |
| 主控 | ESP32-S3-N16R8 | FreeRTOS 任务调度、传感器驱动、HTTP 服务、无线通信 |
| 定位 | ATGM336H（GPS/北斗双模） | NMEA 输出位置、速度、时间、卫星状态 |
| 运动感知 | LIS2DW12TR | 三轴加速度，撞击/静止判决 |
| 环境感知 | SHTC3 | 温度、相对湿度 |
| 局部通信 | SX1268 / Ra-01S（433 MHz） | LoRa 收发与 SOS 接力 |
| 广域通信 | C100m / Air780EPM Cat.1 DTU | 基站串口数据接入公网 TCP |
| 电源 | IP2312 充电 + ME6211 3.3 V LDO + Type-C | 锂电充电、稳压、调试供电 |

完整采购清单与成本（约 612 元）见 [`docs/design.md`](docs/design.md) 第 5.2 节。

### 佩戴式节点引脚

| 功能 | 信号 | GPIO |
| --- | --- | --- |
| SX1268 (SPI2, 2 MHz, Mode 0) | CS / MOSI / MISO / SCK | 9 / 10 / 11 / 12 |
| SX1268 控制 | DIO1 / BUSY / RST | 15 / 14 / 48 |
| **射频开关 PE4259** | TXEN / RXEN | 47 / 13 |
| GPS (UART1, 9600 8N1) | TX / RX | 16 / 17 |
| I2C0 (100 kHz) | SDA / SCL | 39 / 40 |
| LIS2DW12 | 7 位地址 `0x18` | — |
| SHTC3 | 7 位地址 `0x70` | — |
| LED 状态灯 | — | 38 |
| SOS 物理按键 | BOOT | 0 |

### 基站引脚

| 功能 | 信号 | GPIO |
| --- | --- | --- |
| LoRa | 同节点 | 同上 |
| GPS (UART1, 9600) | TX / RX | **4 / 5**（与节点不同） |
| 4G DTU (UART2, 115200) | TX / RX | 17 / 16 |
| LED / 按键 | — | 38 / 0 |

> 基站与节点共用同一套核心板设计，仅 GPS 引脚与 DTU 通路不同。

### PCB

制板文件在 [`hardware/gerber/`](hardware/gerber/)，板尺寸 **62 × 54 mm / 2 层**，
打样参数与**射频板制造注意事项**（天线净空、PE4259 虚焊、工牌卡套不能用金属）见
[`hardware/README.md`](hardware/README.md)。

## 快速开始

### 0. 前置

| 项目 | 版本/要求 |
| --- | --- |
| ESP-IDF | **v5.x**（本项目在 v5.5.2 验证），目标芯片 `esp32s3` |
| Python | 3.9+（指挥中心主链路只用标准库） |
| 硬件 | 至少 1 块节点板 + 1 块基站板 + 2 个 433 MHz 天线 + 1 个 Cat.1 DTU |

### 1. 编译烧录固件

```bash
# 佩戴节点
cd firmware/node
idf.py set-target esp32s3
idf.py build
idf.py -p COM3 flash monitor

# 基站
cd firmware/base_station
idf.py set-target esp32s3
idf.py build
idf.py -p COM3 flash monitor
```

两个工程产物分别是 `lora_rescue_node.bin` 与 `lora_rescue_base_station.bin`。

**烧录前必改**：`firmware/node/main/main.c`

```c
#define NODE_ID "node-01"     // 每块节点唯一，纯 ASCII、不含逗号、≤16 字节
```

以及基站的 `BASE_STATION_ID`。网页端、SOS 去重与接力都以这个 ID 为键，
**两块节点用同一个 ID 会导致互相覆盖状态**。

### 2. 看节点本地页面

节点上电后开启开放热点 **`PCB1`**（无密码）。手机连上后浏览器打开 `http://192.168.4.1/`，
即可看到定位、速度、航向、卫星数、HDOP、SOS 状态、收发帧与周边节点。

### 3. 启动指挥中心

```bash
cd server
pip install -r requirements.txt   # 只有用 MCP/小智 才需要装
cp .env.example .env
python start_system.py            # 或双击 start.bat
```

脚本会拉起 HTTP `8000`（网页）、TCP `8001`（收 DTU）、cpolar 隧道，并**自动打印
DTU 应填的公网 IP 与端口**。只想起本地服务：`python server.py`。

### 3.5 没有硬件也能验证链路（DTU 模拟器）

还没焊板子？用模拟器先把「服务端 → 网页」这段跑通，后面接硬件时问题范围就小一半：

```bash
# 窗口 1：起服务
python server.py

# 窗口 2：模拟 2 个节点，每 3 秒一帧，让 n02 一直发 SOS
python simulate_dtu.py --nodes 2 --interval 3 --sos n02
```

模拟器会像基站一样发帧、收 ACK、发心跳，并打印 `<- ACK` / `<- PONG`。
此时打开 <http://127.0.0.1:8000> 就能看到雷达上一个红色 SOS 点。

协议改动的回归测试：

```bash
python test_server_protocol.py     # 15 项：粘包/半包/去重/ACK/心跳/异常帧/落盘/健康度
```

### 4. 配置 4G DTU（最容易卡住的一步）

DTU 的内部参数**不在代码里**，必须手工配：

1. DTU 上电，用 USB 转串口或配置工具连上（C100m 默认串口 **115200 8N1**）。
2. 配成**透传模式（TCP Client）**，填入 `start_system.py` 打印出的公网 IP 与端口。
3. 串口参数与固件一致：115200、8 数据位、无校验、1 停止位。
4. 接线要**交叉**：ESP32 的 TX(GPIO17) → DTU 的 RX，ESP32 的 RX(GPIO16) ← DTU 的 TX，共地。
5. 在 DTU 里确认已注册上 4G（信号强度、SIM 卡状态）；建议开启心跳/重连。
6. 验证：命令行 `nc -l 8001`（或让小电脑起服务）看是否有 CSV 帧进来。

> ⚠️ 免费 cpolar 的 TCP 端口**每次重启都会变**。换端口后必须回 DTU 改配置，
> 否则会「网页一片安静但代码全对」——这是最容易误判成代码故障的场景。

### 5.（可选）接入小智 / 大模型语音查询

```bash
cd server
# .env 里填 MCP_ENDPOINT（小智平台签发的 wss 地址）
python mcp_pipe.py mcp_sos.py
```

之后问「现在有没有人遇险」，模型会调用 `check_sos_status` 返回危险人员、刚脱险人员或「全员安全」。

## 通信协议

### 协议 v2（当前）与 v1 的区别

v1 是一条裸 CSV，没有序号、没有确认、没有心跳，出了事只能靠猜。v2 在原 CSV **末尾追加**三个字段，
并新增两类控制帧，**旧版服务端仍能解析 v2 帧的前 7 个字段**（向后兼容）：

| 帧类型 | 格式 | 方向 |
| --- | --- | --- |
| 数据帧 | `<ID>,<LAT>,<LON>,<ALT>,<SPD>,<TIME>,<SOS>[,<TEMP>,<HUM>,<SEQ>]` | 节点 → 基站 → 服务端 |
| 心跳 | `PING` / `PONG` | 基站 ⇄ 服务端（30 s 一次） |
| 送达确认 | `ACK,<ID>,<SEQ>` | 服务端 → 基站 →（LoRa 广播）→ 节点 |
| 转发确认 | `ACK,<ID>,<SEQ>` | 节点收到别人 ACK 后仅转发一次，避免风暴 |

### 数据帧字段

```
n01,30.12345,120.54321,45.6,3.2,143025,1,23.4,55,1001
 │      │        │      │    │     │   │   │   │   └─ SEQ：自增序号(0-9999)，用于去重与 ACK 匹配
 │      │        │      │    │     │   │   │   └───── 湿度 %RH（SHTC3）
 │      │        │      │    │     │   │   └───────── 温度 ℃（SHTC3，用于远端判活）
 │      │        │      │    │     │   └───────────── SOS：1=求救，0=正常
 │      │        │      │    │     └───────────────── 北京时间 HHMMSS（UTC+8）
 │      │        │      │    └─────────────────────── 速度 km/h（EMA α=0.2，<1.5 归零）
 │      │        │      └──────────────────────────── 海拔 m（3 阶滑动平均）
 │      │        └─────────────────────────────────── 经度（十进制度）
 │      └──────────────────────────────────────────── 纬度（十进制度）
 └─────────────────────────────────────────────────── 节点 ID（= 工号/姓名缩写）
```

字段是可扩展的：服务端按位置取，`TEMP/HUM` 为空时解析成 `null`（基站自身位置帧就这么发）。

### 为什么要有 SEQ 和 ACK

| 没有它的问题 | 有了之后 |
| --- | --- |
| 中继 3 次 → 网页收到十几条重复报警 | 服务端按 `(ID,SEQ)` 去重，同一帧只记一次 |
| 求救帧丢了没人知道 | 基站 3 s 没收到 ACK 就重传，最多 3 次，耗尽才记为丢弃 |
| 节点不知道有没有人收到，只能一直重发 | 节点收到 ACK 后取消剩余接力，并把 SOS 周期从 5 s 放宽到 30 s |
| 分不清「全员安全」和「网关掉线」 | 心跳 + `/api/health` 的 `ok/age_sec` 一眼看出链路是否活着 |

### `/api/data`（节点本地页面 & 服务端）

节点本地页面 `/api/data`：

```json
{
  "lat": 30.12345, "lat_dir": "N", "lon": 120.54321, "lon_dir": "E",
  "alt": 45.6, "speed": 3.2, "course": 87.0, "hdop": 0.9, "satellites": 11,
  "date": "101225", "time": "143025",
  "msg": "n02,30.1234,...", "tx_msg": "n01,30.12345,...",
  "rx": 12, "tx": 7, "temp": 23.4, "hum": 55.1, "ack": 3
}
```

服务端 `/api/data` 额外提供 `nodes`（按 ID 聚合，含 `temp`/`hum`/`seq`/`lat`/`lon`/`online`/`age_sec`）、
`offline_nodes`（失联节点列表）、`link`（链路统计）与 `recently_resolved` / `resolved_time`
（区分「正在求救」与「刚刚脱险」）。链路健康单独走 `/api/health`：

```json
{"frames_ok": 92, "frames_bad": 0, "dup_dropped": 4, "pings": 10,
 "clients": 1, "age_sec": 0.3, "uptime_sec": 47.1, "ok": true}
```

### LoRa 参数（`lora_sx1268.c`）

| 参数 | 配置 |
| --- | --- |
| 频段 / 功率 | 433 MHz / **+22 dBm** |
| 扩频因子 / 带宽 / 编码率 | **SF12** / 125 kHz / 4-5（LDRO 开） |
| 前导码 / 头 / CRC / IQ | 8 symbols / 显式 / 开 / 不反转 |
| SyncWord | **0x1424**（私有网络，避免同频干扰） |
| 校准 | 强制 LDO 模式，DIO2 自动驱动射频开关 |

> ⚠️ 设计文档里写的是 SF9 / +14 dBm（早期联调参数），**代码实际是 SF12 / +22 dBm**。
> 以代码为准；SF11/SF12 下必须开 LDRO，否则接收端无法锁定。

### MCP 工具

```python
check_sos_status() -> dict
# 返回 {"success": True, "result": "警告：发现紧急情况！【n01】正在遭遇危险..."}
```

判定窗口：`sos==1` 且 5 分钟内 → 危险；`recently_resolved` 且 10 分钟内 → 刚脱险；其余 → 安全。

## 关键算法

**NMEA 解析与坐标校正**：解析 GGA/RMC，正确处理 `strsep` 对空字段（`,,`）的分割，
并把 `DDMM.MMMMM` 转成十进制度——少了这一步地图上会出现「纬度 3424°」这种无效坐标。

**多级滤波**：海拔 3 阶滑动平均；经纬度 EMA（α=0.3）；速度 EMA（α=0.2）+ 1.5 km/h 静止死区。

**三段式跌倒判决**（降低误报）：

```
① 合加速度变化量 diff = |Δx|+|Δy|+|Δz| > 2.5 g  →  标记「疑似撞击」
② 撞击后 1 s 缓冲期结束时，若仍在动 (>0.4 g)      →  判定人为活动，撤销告警
③ 缓冲期后继续观察 5 s（合计 6 s），全程安静       →  判定失能，置位 SOS
```

**SOS 洪泛接力**：`lora_rx_task` 解析 ID 与 SOS 字段，为每人维护 `is_in_danger`。
某人首次以 `SOS=1` 出现时，把原始帧复制进 `relay_queue`（`relay_count=3`），
`tx_task` 每 5 s 发一次并递减；收到该人的 `SOS=0` 后清除状态，使其可再次触发。
每个节点跑同样的逻辑，求救帧因此在未知节点分布下自动向外扩散，无需预设路由。

**前端离线渲染**：无外网环境下用 Canvas 自绘雷达图与轨迹图，Haversine 公式算球面距离、
方位角公式算相对方位，支持双指缩放/单指拖动。

## 蜂窝链路：修复了什么，还差什么

> 链路能跑通，不等于可靠。这一节记录 v1 的真实缺陷、v2 已经修掉的部分，
> 以及仍然存在的风险——后者需要部署方自己权衡。

### ✅ v2 已修复（附验证方式）

| # | 原问题 | 修法 | 验证 |
| --- | --- | --- | --- |
| 1 | TCP 不分帧，粘包/半包直接丢报警 | 服务端按 `\n` 行缓冲累积后再切帧 | 测试用例「粘包时两帧都被解析」「半包拼回后解析正确」 |
| 2 | 无 ACK、无重传、无存活检测 | 帧带 `SEQ`；服务端回 `ACK,ID,SEQ`；基站 3 s 未确认重传，最多 3 次；30 s `PING/PONG` 心跳 | `simulate_dtu.py` 实测每帧都收到 ACK，心跳收到 PONG |
| 3 | UART TX 缓冲为 0，SOS 风暴时阻塞 LoRa 接收 | TX 缓冲提到 2 KB，并改为「队列 + 独立 `dtu_tx_task`」，接收任务永不阻塞写串口 | 代码 + 编译 |
| 4 | 中继 3 次 → 重复报警风暴 | 服务端按 `(ID,SEQ)` 去重；节点收到 ACK 后撤销剩余接力，并把 SOS 周期放宽到 30 s | 测试用例「重复帧被去重计数 dup+3」 |
| 7 | 状态只在内存，重启即丢 | 每帧落盘 `server/data/frames.jsonl` | 测试用例「帧日志落盘」 |
| 8 | 基站上报 `TIME=000000` | 基站解析 GGA 时间并按 UTC+8 上报 | 代码 |
| 新增 | 温湿度只在节点本地显示 | CSV 末尾追加 `TEMP,HUM`，云端 `nodes[id].temp/hum` 可查 | 测试用例「温湿度解析」 |
| 新增 | 无法判断链路死活 | `/api/health` 返回 `ok / age_sec / frames_bad / dup_dropped` | 实测 |

代码位置：

| 功能 | 位置 |
| --- | --- |
| 行分帧、去重、ACK、落盘、健康度 | `server/server.py`（`handle_line()` / `_dedupe_hit()` / `/api/health`） |
| 重传、心跳、DTU 收发 | `firmware/base_station/main/main.c`（`pending_retry()` / `dtu_tx_task()` / `dtu_rx_task()`） |
| ACK 解析与转发、SOS 节流 | `firmware/node/main/main.c`（`handle_ack_frame()` / `tx_task()`） |

### ⚠️ 仍然存在的问题（v2 没解决）

| # | 问题 | 影响 | 建议 |
| --- | --- | --- | --- |
| A | 8001 端口无鉴权 | 任何人可伪造 SOS，或伪造 `SOS=0` 让真求救变「已安全」 | 帧加 HMAC；或改用 MQTT + 账号密码/TLS |
| B | 免费 cpolar 端口每次重启都变 | DTU 还连旧端口 → 静默失联 | 换固定域名方案（付费 FRP / MQTT Broker） |
| C | DTU 参数完全外置，代码零交互 | 换现场要重配，配错没有任何提示 | 心跳失败时至少在基站网页与串口报警（已有 `dtu_ok` 字段可接） |
| D | 单频单信道、无 CSMA/CAD 退避 | 节点一多，SF12 长帧必然碰撞 | 加信道活动检测退避，或分信道/分时隙 |
| E | 服务端单进程内存态 | 高并发下线程锁竞争 | 换 FastAPI + SQLite/时序库 |
| F | 空口无加密 | LoRa 可被嗅探、伪造 | AES-CTR + 每节点独立密钥 |
| G | 重传是整帧重放 | 极端情况下重复帧仍会到达 | 已有 180 s 去重窗口兜底，可调大 `DEDUP_TTL_SEC` |
| H | ACK 需要多跳才能回到报警人 | 报警人 3 跳外可能收不到「已送达」 | 现在每个节点只转发一次 ACK；网络很稀疏时仍可能收不到 |

### 链路健康怎么用

```bash
curl http://127.0.0.1:8000/api/health
# {"frames_ok":92,"frames_bad":0,"dup_dropped":4,"pings":10,"clients":1,
#  "age_sec":0.3,"uptime_sec":47.1,"ok":true}
```

| 现象 | 含义 | 处理 |
| --- | --- | --- |
| `ok=false`，`age_sec` 持续变大 | 链路断了，**不是**没人报警 | 查 DTU 是否在线、端口是否过期 |
| `frames_bad` 快速增长 | 帧格式/波特率/接线不对 | 核对 115200 8N1、TX/RX 交叉 |
| `dup_dropped` 快速增长 | 中继在正常工作，同一报警被反复送达 | 正常现象；若过多说明有节点在疯狂重发 |

## 复刻指南与注意事项

> 目标：让拿到这份仓库的人能真的复刻出来，而不是卡在「SPI 通了但发不出去」。

### A. 打样与焊接

| 步骤 | 要点 |
| --- | --- |
| 1. 打板 | 用 [`hardware/gerber/`](hardware/gerber/) 的 zip，62×54 mm 两层；**换板厚会改变射频走线阻抗** |
| 2. 贴片 | 可用 `FlyingProbeTesting.json` 走嘉立创 SMT；PE4259、SX1268 建议手工补焊并放大镜检查 |
| 3. 上电前 | 万用表确认 3.3 V 输出正常、电池极性正确（IP2312 接反会烧板） |
| 4. 天线 | 433 MHz 天线接 IPEX，**天线区域严禁走线铺铜、严禁贴金属卡套** |

### B. 固件

| 步骤 | 要点 |
| --- | --- |
| 1. 改身份 | `NODE_ID` / `BASE_STATION_ID`，两块板不要同 ID |
| 2. 编译 | 两个工程分别 `idf.py set-target esp32s3 && idf.py build` |
| 3. 看自检日志 | 串口出现「硬件自检通过！SPI 通信正常，SyncWord: 14 24」才继续 |
| 4. 若报错 | 自检失败时会打印接线表，按提示查 SPI 四根线是否接反 |
| 5. 基站传感器 | 基站固件里 I2C/加速度两块代码被 `#if 0` 禁用（当前只跑 LoRa + GPS）。想启用：把 `main.c` 里两处 `#if 0` 改成 `#if 1` 并放开 `app_main` 中对应的初始化和 `xTaskCreate`——**已验证这样改可以正常编译** |
| 6. 建议 | 首次联调先把 `SHOCK_THRESHOLD` 调小、缩短观察窗，方便手动触发验证链路 |

### C. 联调顺序（强烈建议按这个顺序，否则很难定位问题）

```
① 单板自检     串口看 SPI/SyncWord 自检是否通过
② 两块板对收   两节点互相 RSSI 是否正常，能否收到对方的 CSV
③ 节点本地页  手机连 PCB1，看 /api/data 是否有数据
④ LoRa → 串口  基站串口打印 "LoRa Received: ..."（先别接 DTU）
⑤ 串口 → DTU   用 USB-TTL 在电脑上看 DTU 吐出来的数据
⑥ DTU → 服务   nc -l 8001 看有没有帧进来
⑦ 服务 → 网页  http://127.0.0.1:8000 看节点是否出现
⑧ SOS 全链路   长按 3 秒，看网页是否红色告警
```

**每一环都用最笨的办法验证过，再去接下一环**——这是这类「无线 + 蜂窝 + Web」多跳链路
最快排障的方式。

### D. 常见故障对照表

| 现象 | 最可能的原因 | 处理 |
| --- | --- | --- |
| 串口打印 SPI 读到 `00 00` / `FF FF` | SPI 接线错/虚焊/CS 不匹配 | 对照自检日志里的接线表重接 |
| SPI 正常但对方收不到 | 射频开关没切到 TX | 检查 DIO2 配置与 TXEN/RXEN 是否焊好、PE4259 是否虚焊 |
| 能收到但 CRC 一直错 | SF/BW/CR/SyncWord 不一致，或 SF12 没开 LDRO | 两端参数必须完全一致 |
| 发射瞬间板子反复重启 | 供电不足（峰值 120 mA） | 接电池；临时把 Wi-Fi 降到 2 dBm |
| 节点页面打不开 | 没连 `PCB1`，或 AP 未起来 | 先连热点，再访问 `192.168.4.1` |
| I2C 读不到器件 | 上拉缺失 / 地址不对 | 跑 `i2c_scanner()` 看实际地址（LIS2DW12 可为 0x18/0x19） |
| GPS 一直没数据 | 引脚或 TX/RX 交叉 | 节点是 TX16/RX17，基站是 TX4/RX5；室内无星属正常 |
| 基站串口有数据但网页没反应 | DTU 端口/地址过期（cpolar 重启） | 重新看 `start_system.py` 打印的地址，回 DTU 改 |
| 网页收到数据但 ID 混乱 | 两帧粘包（TCP 无分帧） | 见上文 `蜂窝链路的已知问题 #1` |

### E. 现场部署注意

1. **先测覆盖**：带着节点绕场走一圈，看基站侧 RSSI 与收包率，再决定基站位置。
2. **基站尽量高**：LoRa 绕射好但穿透有限，架高比加功率有效。
3. **不要贴金属**：工牌卡套、金属机柜、钢板桌面都会严重削弱 433 MHz。
4. **多基站**：单基站是单点故障，有条件部署 2 个以上（`BASE_STATION_ID` 区分）。
5. **DTU 断网是常态**：现场必须有人盯「最后收到数据时间」，别把「安静」当成「安全」。

## 优点与局限

### 优点

| 维度 | 说明 |
| --- | --- |
| **携带率设计** | 工牌形态把应急设备变成日常必需品，节点密度上去了，洪泛接力的价值才成立 |
| **无蜂窝也能求救** | 433 MHz 私有 LoRa 网络 + 多节点自主接力，不依赖任何运营商基础设施 |
| **端到端闭环** | 固件 → 网关 → 服务端 → 网页 → AI 语音，全部开源可复刻 |
| **离线可用** | 节点自带 Wi-Fi AP + 内嵌网页，无外网也能现场查看；前端用 Canvas 自绘雷达/轨迹 |
| **成本低** | 整机物料约 612 元/套，单节点百元级，比专业搜救终端低一个数量级 |
| **工程细节扎实** | 射频开关双保险、SPI 硬件自检、LDRO、供电降功率等，都是真机踩坑后写进去的 |
| **协议极简** | CSV 帧，任何语言都能解析，方便二次开发 |
| **链路可观测** | v2 有 ACK/重传/心跳，`/api/health` 能直接回答「是没人报警还是网关挂了」 |

### 局限（诚实版）

| 维度 | 问题 |
| --- | --- |
| **可靠性** | v2 已补 ACK/重传/去重/分帧/心跳；仍缺 OTA、多基站冗余，且重传是整帧重放 |
| **安全性** | 帧无加密无签名，8001 端口无鉴权，可被伪造 SOS 或伪造「安全」（**当前最大缺口**） |
| **容量** | 单频单信道 + SF12（单帧空口约 1–2 s），节点一多就会碰撞；没有 CSMA/CAD 退避 |
| **无卫星即失明** | 设想中的 LDR/陀螺仪航位推算**尚未实现**，室内/遮挡下没有位置 |
| **穿墙被夸大风险** | 433 MHz 对砖墙尚可，对钢筋混凝土与土石掩埋衰减极大；「被埋也能找到」属于概率事件而非保证 |
| **体温判活只有数据** | 温度已上云，但判据算法没做；「体温≈环境温度」需贴皮肤且受环境温漂影响，误判代价极高 |
| **功耗** | Wi-Fi AP 常开、无深度睡眠策略，工牌形态要戴一整天的话续航是硬伤 |
| **跌倒算法未标定** | 阈值（2.5 g / 0.4 g / 6 s）为经验值，缺少不同体型/佩戴位置的实测标定 |
| **单点故障** | 单基站；基站掉线 = 全场失联 |
| **AI 侧只是查询** | MCP 仅提供状态查询，没有调度、没有回复通道（指挥端无法回「已收到」给节点） |

## 实测记录与性能说明

以下为主观现场记录，**不是实验室指标**，复刻效果受环境影响很大：

| 项目 | 观察值 | 备注 |
| --- | --- | --- |
| 穿墙 | 隔 5 面普通墙体仍能通信 | 砖混结构、SF12/+22 dBm；**钢筋混凝土、金属防火门会显著劣化** |
| 通信距离 | 户外视距数百米量级 | 与天线、架高、净空强相关，未做严格测距 |
| GPS 首次定位 | 冷启动约 30 s–2 min | 室内无星，需户外 |
| 上报周期 | 常规 10 s / SOS 5 s | SF12 下单帧空口时间较长，周期再短会挤爆信道 |

> 关于「被埋也能找到」：**请理性理解**。433 MHz 在土壤中的衰减非常大（数十 dB/m 量级），
> 被完全掩埋时能否收到主要取决于压埋空隙、深度、天线朝向与巧合。
> 正确的表述是：**相比 2.4 GHz 方案有明显更好的绕射与穿透概率**，
> 而不是「埋了也一定能找到」。真要用于震后搜救，应配合声波/雷达等探测手段。

## 图片与视频

演示视频已随仓库提供（`docs/media/`，共约 84 MB）。GitHub 的 Markdown 不支持直接内嵌本地 mp4，
点下面的链接即可播放（或下载后本地看）：

| 视频 | 内容 | 大小 |
| --- | --- | --- |
| [00-项目演示.mp4](docs/media/00-项目演示.mp4) | 整体演示：佩戴节点 → LoRa 中继 → 基站 → 网页告警 | 9.1 MB |
| [01-作品背景.mp4](docs/media/01-作品背景.mp4) | 立题背景与要解决的问题 | 5.3 MB |
| [02-作品组成.mp4](docs/media/02-作品组成.mp4) | 硬件组成与各部分说明 | 46.1 MB |
| [03-佩戴端功能展示.mp4](docs/media/03-佩戴端功能展示.mp4) | 节点端：定位、页面、SOS 触发 | 24.0 MB |

也可在立创开源平台的项目主页在线观看：<https://diy.szlcsc.com/p/ggz946929/project_qioxgaqa>

> 📌 **仓库体积说明**：视频合计约 84 MB，会让 `git clone` 变慢。如果你更在意克隆速度，
> 可以把这些 mp4 挪到 GitHub Releases 或 Bilibili，仓库里只留链接——README 的表格换成链接即可。

### 还缺实拍图

目前仓库里**没有实物照片和界面截图**（立创页面上的图是平台默认缩略图，不是作品实拍）。
欢迎补充到 `docs/images/`，按下面的命名放进来，README 会更好维护：

```
docs/images/
├── hardware-pcb.jpg     # PCB 实物
├── hardware-worn.jpg    # 工牌佩戴效果
├── ui-dashboard.png     # 网页指挥舱截图
├── ui-node-page.png     # 节点本地页面（雷达图）
└── demo-*.gif           # 短动图（单张 < 2 MB，适合放 README 顶部）
```

单张图片建议控制在 300 KB 以内（超过 1 MB 的截图先压缩一下）。

## 路线图

按「对救命重要程度 × 改动成本」排序。**✅ 表示 v2 已完成**。

**P0 可靠性**

- [x] TCP 服务端按 `\n` 分帧，修掉粘包/半包丢报警
- [x] 帧加 `seq` + 服务端 ACK + 基站重传队列
- [x] 云端按 `(ID, seq)` 去重，消灭中继风暴导致的重复告警
- [x] 链路健康接口 `/api/health`（网页指示灯待接）
- [x] DTU 零交互 → 改成 `PING/PONG` 心跳探测（不依赖 DTU 是否支持 AT 指令）
- [x] 基站自身上报帧的 `TIME` 用真实 GPS 时间
- [ ] 网页顶部增加「链路健康」指示灯（数据已就绪，缺前端）

**P1 安全与可用性**

- [ ] 帧加 HMAC 签名，8001 端口拒绝未认证数据（**当前最大缺口**）
- [ ] 状态落 SQLite，支持历史轨迹回放（现在是 JSONL 追加日志，够复盘但不好查询）
- [ ] `sdkconfig`：当前 `FLASHSIZE=2MB`、未启用 PSRAM，而硬件是 **N16R8**（16 MB/8 MB）；
      目前 ~870 KB 固件能跑，但加功能会撞 1 MB 分区上限，建议改 16 MB 并开 Octal PSRAM

**P2 工牌化（提升携带率与实用性）**

- [ ] 电子墨水屏显示姓名/工号/二维码
- [ ] RFID/NFC 打卡（RC522/PN532），兼门禁与考勤
- [ ] 深度睡眠 + 加速度中断唤醒，解决整日佩戴续航
- [ ] 电量上报 + 低电告警
- [ ] 佩戴检测（取下即停报，避免误报）

**P3 感知升级（把构想变成代码）**

- [x] 温湿度进 CSV 帧 + 云端展示（体温判活的第一步）
- [ ] 「疑似失能」判据算法（体温≈环境温度且长时间无体动 → 降优先级提示，**不做「已无气息」的断言**）
- [ ] 6 轴 IMU 航位推算（无 GPS 时的近似轨迹），需步长估计与零速修正
- [ ] LDR 环境光作为「被掩埋/黑暗」辅助判据
- [ ] 气压计（BMP280）辅助楼层/高度判断
- [x] 双向确认：指挥端回 ACK，节点 LED 提示「已收到」（蜂鸣器需加硬件）

**P4 工程化**

- [x] 服务端协议回归测试（`test_server_protocol.py`，15 项）
- [x] 无硬件可验证的 DTU 模拟器（`simulate_dtu.py`）
- [ ] 固件侧单元测试（当前只能靠编译 + 上板联调）
- [ ] `sdkconfig.defaults` 固化关键配置
- [ ] 支持多基站与基站间去重
- [ ] 前端资源内嵌，彻底离线可用（现在字体/告警音走 CDN）

## 贡献

欢迎提 Issue / PR。请遵循：

- 提交前 `idf.py build` 通过（两个固件工程都要）；
- 不要提交 `.env`、`cpolar.yml`、`sdkconfig`、`build/`、`.venv/` 与任何真实令牌；
- 新增依赖请更新 `server/requirements.txt`；
- 改动通信帧格式时必须同步更新本文档的协议章节与服务端解析；
- 涉及急救判据（跌倒、体温、生命体征）的改动，请说明误报/漏报的取舍依据。

## 许可证

本项目基于 **GNU General Public License v3.0** 发布，全文见 [LICENSE](LICENSE)。
与立创开源平台登记协议一致。可自由使用、修改、分发；**衍生作品需同样以 GPL-3.0 开源**。

硬件设计文件（`hardware/`）同样适用 GPL-3.0。

## 致谢

- 立创商城 / 嘉立创 —— 第 11 届立创电子设计大赛与 PCB 打样支持
- Espressif、Semtech、ST、Sensirion、中科微电子 —— 器件与完善的数据手册
- 全国大学生物联网设计竞赛组委会
- 参考规范：[Model Context Protocol](https://modelcontextprotocol.io/)
