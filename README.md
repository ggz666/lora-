# 搜救织网签 · LoRa 端云协同智能搜救系统

> **平时是工牌，出事是求救器。**
> 一块 62 × 54 mm、可以天天别在胸前的工牌，内置 GPS/北斗 + 三轴加速度 + 温湿度 + 433 MHz LoRa，
> 跌倒昏迷自动报警、长按 3 秒手动 SOS、求救信号由周围节点自动接力，
> 经 4G 网关送到网页指挥舱与 AI 语音助手。

![项目封面：搜救织网签](docs/images/cover.png)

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
- [蜂窝链路的已知问题](#蜂窝链路的已知问题)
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
| 4G 回传 | `firmware/base_station/main/main.c` | LoRa 帧加 `\r\n` 写入 UART2 → DTU 透传（**可靠性问题见下文**） |
| 指挥中心 | `server/server.py` | TCP 8001 收数据 / HTTP 8000 出网页与 API，多节点按 ID 聚合 |
| 一键部署 | `server/start_system.py` | 拉起服务 + cpolar 隧道 + 自动解析公网 IP/端口打印给 DTU |
| AI 语音查询 | `server/mcp_sos.py` + `mcp_pipe.py` | MCP 工具 `check_sos_status`，区分「正在求救」与「刚脱险」 |
| 温湿度采集 | `shtc3_read_temp_hum()` | **仅用于节点本地页面显示，未进入 LoRa 帧**（见下） |

### 🟡 部分实现（有硬件/有代码，但链路不通）

| 能力 | 现状 | 差什么 |
| --- | --- | --- |
| 体温判活 | SHTC3 能测环境温湿度，数据只挂在节点本地页面 | **没有进 CSV 帧**、没有云端展示、没有「体温≈环境温度」的判据算法 |
| 基站自身定位 | 基站有 GPS 任务并经 DTU 上报 | 上报帧的 `TIME=000000`、`SOS=0` 是硬编码占位 |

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
│   ├── server.py              # TCP 8001 收 DTU / HTTP 8000 出网页与 API
│   ├── start_system.py        # 一键启动 + 内网穿透 + 打印 DTU 配置
│   ├── mcp_sos.py             # MCP 工具：SOS 状态查询
│   ├── mcp_pipe.py            # MCP stdio ↔ WebSocket 桥接（小智接入）
│   ├── templates/index.html   # 网页救援指挥舱
│   └── .env.example           # 凭据模板（真实 .env 不入库）
├── dashboard/                 # 基站监控大屏（早期 MQTT 版，实验性，见其 README）
├── docs/
│   ├── design.md / design.docx  # 完整设计文档（需求/创新/实现/成本/复刻映射）
│   ├── base-station.docx        # 基站说明
│   ├── 4G-DTU-C100m.pdf         # Cat.1 DTU 手册
│   └── images/cover.png         # README 封面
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

### 空口状态帧（CSV，逗号分隔）

```
node-01,30.12345,120.54321,45.6,3.2,143025,1
   │        │        │      │    │     │   └─ SOS 标志：1=求救，0=正常
   │        │        │      │    │     └───── 北京时间 HHMMSS（UTC+8）
   │        │        │      │    └─────────── 速度 km/h（EMA α=0.2，<1.5 归零）
   │        │        │      └──────────────── 海拔 m（3 阶滑动平均）
   │        │        └─────────────────────── 经度（十进制度）
   │        └──────────────────────────────── 纬度（十进制度）
   └───────────────────────────────────────── 节点 ID（= 工号/姓名缩写）
```

**当前帧里没有温湿度、没有电池电量、没有序号**——这是体温判活做不起来、
重复帧无法在协议层去重的直接原因（详见下一节）。

### `/api/data`（节点本地页面 & 服务端）

```json
{
  "lat": 30.12345, "lat_dir": "N", "lon": 120.54321, "lon_dir": "E",
  "alt": 45.6, "speed": 3.2, "course": 87.0, "hdop": 0.9, "satellites": 11,
  "date": "101225", "time": "143025",
  "msg": "n02,30.1234,...", "tx_msg": "node-01,30.12345,...",
  "rx": 12, "tx": 7, "temp": 23.4, "hum": 55.1
}
```

服务端把每个节点按 ID 聚合进 `nodes`，并额外记录 `recently_resolved` / `resolved_time`，
用于区分「正在求救」与「刚刚脱险」。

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

## 蜂窝链路的已知问题

> 这一节是**当前代码的真实短板**。链路能跑通（节点 → 基站 → DTU → TCP → 网页），
> 但离「救命级可靠」还差得远。按严重程度排序，每条都给出代码位置和改法。

### 🔴 1. TCP 层没有分帧，会丢报警（最危险）

`server/server.py` 的 `DTUTCPHandler.handle()`：

```python
data = self.request.recv(1024)
msg = data.decode('utf-8', errors='ignore').strip()
parts = msg.split(',')
if len(parts) >= 7: ...
```

它假设「一次 `recv` = 一帧完整 CSV」，但 TCP 是**字节流**：

| 实际情况 | 后果 |
| --- | --- |
| 两帧挤进一个 TCP 段（4G 网络下很常见） | `parts[6]` 取到第一帧的 SOS，第二个人**整条被吞**，或 ID 变成拼接字符串 |
| 一帧被拆成两个 TCP 段 | `len(parts) < 7` → **直接丢弃，报警消失** |
| 帧尾的 `\r\n` | 被 `.strip()` 抹掉，等于放弃了唯一可用的分隔符 |

**改法**（服务端保留行缓冲）：

```python
self.buf = getattr(self, 'buf', '') + data.decode('utf-8', 'ignore')
while '\n' in self.buf:
    line, self.buf = self.buf.split('\n', 1)
    handle_frame(line.strip())
```

### 🔴 2. 没有 ACK、没有重传、没有链路存活检测

- 基站 `uart_write_bytes()` 直接把帧丢给 DTU，**不检查 DTU 是否注册上 4G、TCP 是否连着**
  （`firmware/base_station/main/main.c` `lora_rx_task()` / `tx_task()`）。
- 服务端收到就存内存，**不回任何确认**。
- 结果：链路断开时，求救帧静默消失；网页端无法区分「全员安全」和「网关掉线」。

**改法**：帧加序号 `seq`，服务端回 `ACK,ID,seq`；基站维护环形缓冲 + 超时重传；
网页增加「最后收到数据时间 / 链路健康」指示。

### 🟠 3. UART TX 缓冲为 0，SOS 风暴时会阻塞接收

```c
uart_driver_install(DTU_UART_NUM, BUF_SIZE * 2, 0, 0, NULL, 0);
//                               rx=2048      ^tx=0
```

`tx_buffer_size = 0` 表示**无发送缓冲**，写操作会阻塞到硬件 FIFO 有空位。当多个节点
同时中继 SOS（正是最需要收数据的时候），`lora_rx_task` 会被卡在 `uart_write_bytes` 里，
**期间收不到任何 LoRa 帧**。

**改法**：`tx_buffer_size` 给 2 KB，改用 `uart_write_bytes_with_break` 之外的
非阻塞队列（或单独一个 `dtu_tx_task` + FreeRTOS 队列解耦）。

### 🟠 4. 中继 3 次 + 云端无去重 = 报警风暴

一个 SOS 会被 N 个节点各转发 3 次，基站照单全收全部上传。服务端 `global_state["nodes"]`
只是覆盖写，于是：

- 同一人被重复告警十几次，指挥端无法判断是「新报警」还是「旧帧重传」；
- `recently_resolved` 被后续重复的 `SOS=1` 反复覆盖；
- 救援结束（`SOS=0`）后，队列里残留的中继帧可能又把状态翻回危险。

**改法**：协议里加 `(ID, 消息序号)` 去重窗口；或利用 LoRa 已有的组播思路，
中继时标记 `relay_hops`，服务端只认 hop=0 与 hop=1。

### 🟠 5. 公网入口每次重启都变，且无自动下发

免费 cpolar 的 TCP 端口随重启变化，而 DTU 的服务器地址是**人工填在 DTU 里**的。
服务重启后端口变了，DTU 还在连老端口 → 静默失败。

**改法**：改 MQTT（域名固定、自带重连与 QoS1）替代「DTU → 裸 TCP」；
或至少让服务端在端口变化时告警，并把配置推给 DTU（若 DTU 支持远程配置）。

### 🟠 6. 8001 端口对公网完全无鉴权

任何人只要知道隧道地址，就能往你的 TCP 端口塞一行假 CSV：伪造 SOS 制造恐慌，
或伪造 `SOS=0` 让真正的求救被标记为「已安全」。这在真实救援场景里是不可接受的。

**改法**：帧加 HMAC 签名或共享密钥；或换 MQTT + 账号密码/TLS。

### 🟡 7. 状态只在内存，重启即丢

`global_state` 是进程内字典，服务重启后历史全没，也没有落盘日志用于事后复盘。

**改法**：SQLite 追加写入（帧原文 + 接收时间），网页从库里查历史轨迹。

### 🟡 8. 字段语义不一致

基站自己上报的帧固定 `TIME=000000`、`SOS=0`（`BASE_STATION_ID,lat,lon,alt,0.0,000000,0`）。
服务端目前只用接收时间排序，暂未出错，但字段语义与其他节点不一致，后续做轨迹回放会坑。

### 🟡 9. DTU 完全零交互

代码里没有任何 AT 指令，DTU 的 APN、服务器地址、心跳全靠人工。现场换网络 = 重新配一遍，
而且**没有任何自检**能告诉你「串口通了但 DTU 没上网」。

**改法**：启动时用 AT 指令读 `AT+CSQ`/`AT+CIPSTATUS`，把结果打到网页上，
让「网络问题」和「代码问题」一眼可区分。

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

### 局限（诚实版）

| 维度 | 问题 |
| --- | --- |
| **可靠性** | 无 ACK/重传/去重，无链路健康检测；TCP 不分帧会丢报警（详见上文） |
| **安全性** | 帧无校验无加密，8001 端口无鉴权，可被伪造 SOS 或伪造「安全」 |
| **容量** | 单频单信道 + SF12（单帧空口约 1–2 s），节点一多就会碰撞；没有 CSMA/CAD 退避 |
| **无卫星即失明** | 设想中的 LDR/陀螺仪航位推算**尚未实现**，室内/遮挡下没有位置 |
| **穿墙被夸大风险** | 433 MHz 对砖墙尚可，对钢筋混凝土与土石掩埋衰减极大；「被埋也能找到」属于概率事件而非保证 |
| **体温判活未闭环** | 温湿度只在本地显示、未上云，且「体温≈环境温度」需贴皮肤且受环境温漂影响，误判代价极高 |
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

项目演示视频与实拍图托管在立创开源平台的项目主页：
👉 <https://diy.szlcsc.com/p/ggz946929/project_qioxgaqa>

README 里的封面图在 [`docs/images/cover.png`](docs/images/cover.png)。

**视频为什么没放进仓库**：原始演示视频单个 5–46 MB（4 个合计约 84 MB），
直接提交会让仓库体积膨胀到不可维护。推荐做法：

1. **上传到 Bilibili / 腾讯视频**，在这里放播放链接（推荐，最省事）；
2. 或用 **Git LFS** 单独管理 `docs/media/*.mp4`；
3. 图片（截图、实物照、界面图）仍建议直接放 `docs/images/`，单张控制在 300 KB 以内。

想补充图片时按这个命名放进来，README 会好维护得多：

```
docs/images/
├── cover.png          # 封面（已有）
├── hardware-*.jpg     # 实物/PCB 照片
├── ui-dashboard.png   # 网页指挥舱截图
├── ui-node-page.png   # 节点本地页面截图
└── demo-*.gif         # 短动图（单张 < 2 MB）
```

## 路线图

按「对救命重要程度 × 改动成本」排序：

**P0 可靠性（优先）**

- [ ] TCP 服务端按 `\n` 分帧，修掉粘包/半包丢报警
- [ ] 帧加 `seq` + 服务端 ACK + 基站重传队列
- [ ] 云端按 `(ID, seq)` 去重，消灭中继风暴导致的重复告警
- [ ] 网页增加「最后收到数据 / 链路健康」指示灯
- [ ] DTU 零交互 → 启动读 `AT+CSQ`/`AT+CIPSTATUS`，把网络状态打到网页

**P1 安全与可用性**

- [ ] 帧加 HMAC 签名，8001 端口拒绝未认证数据
- [ ] 状态落 SQLite，支持历史轨迹回放
- [ ] `sdkconfig`：当前 `FLASHSIZE=2MB`、未启用 PSRAM，而硬件是 **N16R8**（16 MB/8 MB）；
      目前 ~860 KB 固件能跑，但加功能会撞 1 MB 分区上限，建议改 16 MB 并开 Octal PSRAM
- [ ] 基站自身上报帧的 `TIME` 用真实 UTC

**P2 工牌化（提升携带率与实用性）**

- [ ] 电子墨水屏显示姓名/工号/二维码
- [ ] RFID/NFC 打卡（RC522/PN532），兼门禁与考勤
- [ ] 深度睡眠 + 加速度中断唤醒，解决整日佩戴续航
- [ ] 电量上报 + 低电告警
- [ ] 佩戴检测（取下即停报，避免误报）

**P3 感知升级（把构想变成代码）**

- [ ] 温湿度进 CSV 帧 + 云端展示（体温判活的第一步）
- [ ] 6 轴 IMU 航位推算（无 GPS 时的近似轨迹），需步长估计与零速修正
- [ ] LDR 环境光作为「被掩埋/黑暗」辅助判据
- [ ] 气压计（BMP280）辅助楼层/高度判断
- [ ] 双向确认：指挥端回 ACK，节点用 LED/蜂鸣提示「已收到，救援在路上了」

**P4 工程化**

- [ ] 协议解析与接力状态机单元测试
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
