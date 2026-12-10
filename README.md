# LoRa 端云协同智能搜救系统

> 可穿戴节点 + LoRa 自组网 + 4G 网关 + 网页指挥舱 + 大模型语音查询。
> 在**没有蜂窝网络**的山区、林区、灾害现场，把「人找人」变成「图上定位找人」。

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)
![ESP-IDF](https://img.shields.io/badge/ESP--IDF-v5.x-red)
![MCU](https://img.shields.io/badge/MCU-ESP32--S3-green)
![LoRa](https://img.shields.io/badge/LoRa-433MHz-orange)

> **English** — A wearable ESP32-S3 search-and-rescue node with GPS, a 3-axis accelerometer and a temperature/humidity sensor. It reports compact CSV state frames over a private 433 MHz LoRa network (SX1268), relays any first-seen SOS frame three times at 5 s intervals, and can be monitored from a phone through an embedded Wi-Fi AP page. A base-station variant forwards frames through a 4G DTU to a small Python command center (TCP 8001 / HTTP 8000) with a live dashboard, plus an MCP tool so an AI voice assistant can answer "is anyone in danger right now?".

---

## 目录

- [项目背景](#项目背景)
- [系统架构](#系统架构)
- [功能特性](#功能特性)
- [仓库结构](#仓库结构)
- [硬件组成与引脚](#硬件组成与引脚)
- [快速开始](#快速开始)
- [通信协议](#通信协议)
- [关键算法](#关键算法)
- [实际调试中踩过的坑](#实际调试中踩过的坑)
- [已知问题与路线图](#已知问题与路线图)
- [贡献](#贡献)
- [许可证](#许可证)
- [致谢](#致谢)

---

## 项目背景

在山地搜救、地震/洪涝灾区、无公网覆盖的野外作业等场景中，普遍存在三个痛点：

1. **没有信号**——手机无服务，人员位置无法回传；
2. **无法主动呼救**——遇险者可能跌倒昏迷、体力不支，根本按不了手机；
3. **缺乏态势**——搜救方只能地毯式搜索，效率极低。

本系统用 **可穿戴节点 + 中继基站 + 远程指挥中心** 的低功耗可离线方案解决上述问题：
指挥端实时掌握每名队员的经纬度、海拔、速度、航向与生命体征状态；一旦有人跌倒或主动求救，
系统自动告警并**逐级中继回传**，把「人找人」变成「图上定位找人」。

本项目为 **立创电子设计大赛（第 11 届）**「搜救织网签」作品，也用于全国大学生物联网设计竞赛。
项目主页：<https://diy.szlcsc.com/p/ggz946929/project_qioxgaqa>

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
所有节点与基站、服务端都按字段位置解析，LoRa 空口开销最小。

## 功能特性

| 能力 | 说明 |
| --- | --- |
| **多源感知** | GPS/北斗经纬度、海拔、速度、航向、卫星数、HDOP + 三轴加速度 + 温湿度 |
| **三段式跌倒判决** | 撞击 → 静止观察 → 若期间恢复动作则撤销，6 s 内持续安静才判定失能并触发 SOS |
| **手动 SOS** | 长按 BOOT 键 3 s 直接求救（10 Hz 采样计 30 次） |
| **SOS 洪泛接力** | 任一节点**首次**收到某人的 SOS 后，入队并以 5 s 间隔转发 3 次；按 ID 去重避免信道拥塞 |
| **自适应上报** | 常规 10 s 一帧；进入 SOS 自动缩短到 5 s |
| **离线本地可视化** | 节点自开 Wi-Fi AP + HTTP 服务，前端页面以 C 字符串内嵌进固件，手机连上即可看雷达/轨迹/日志 |
| **远距离回传** | 基站经 4G DTU 透传到公网 TCP，主控完全不感知 AT 指令与 TCP/IP 细节 |
| **AI 语音指挥** | MCP 工具 `check_sos_status`，让大模型直接回答「现在有没有求救信号」 |
| **一键部署** | `start_system.py` 拉起服务 + 内网穿透，并自动解析出 DTU 需要填的公网 IP/端口 |

## 仓库结构

```
.
├── firmware/
│   ├── node/                  # 佩戴式节点固件 (ESP-IDF 工程)
│   │   ├── main/main.c        # 任务划分、NMEA 解析、滤波、跌倒判决、SOS 接力
│   │   ├── main/lora_sx1268.c # SX1268 寄存器级驱动（SPI2 裸寄存器，未用现成库）
│   │   ├── main/wifi_web_server.c  # Wi-Fi AP + HTTP Server + /api/data
│   │   └── main/web_page.h    # 内嵌到固件里的本地前端页面
│   └── base_station/          # 基站固件：LoRa 汇聚 + 4G DTU 透传 + 自身定位
├── server/                    # PC 端指挥中心 (Python 3.9+，纯标准库)
│   ├── server.py              # TCP 8001 收 DTU / HTTP 8000 出网页与 API
│   ├── start_system.py        # 一键启动 + 内网穿透 + 打印 DTU 配置
│   ├── mcp_sos.py             # MCP 工具：SOS 状态查询
│   ├── mcp_pipe.py            # MCP stdio ↔ WebSocket 桥接（小智接入）
│   ├── templates/index.html   # 网页救援指挥舱
│   └── .env.example           # 凭据模板（真实 .env 不入库）
├── dashboard/                 # 基站监控大屏（独立静态页面）
├── docs/
│   ├── design.docx            # 完整设计文档（需求/创新/实现/成本）
│   ├── base-station.docx      # 基站说明
│   └── 4G-DTU-C100m.pdf       # C100m Cat.1 DTU 手册
├── LICENSE                    # GPL-3.0
└── README.md
```

> 注：`firmware/*/` 是**两个独立的 ESP-IDF 工程**，各自有 `CMakeLists.txt`，需分别 `idf.py build`。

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

完整采购清单与成本（约 612 元）见 [`docs/design.docx`](docs/design.docx) 第 5.2 节。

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

> 基站与节点共用同一套核心板设计，仅 GPS 引脚与 DTU 通路不同；改板时只改各工程 `main.c` 顶部的 `#define`。

## 快速开始

### 1. 编译烧录固件

前置：ESP-IDF **v5.x**（本项目在 v5.5.2 上验证），目标芯片 `esp32s3`。

```bash
# 佩戴节点
cd firmware/node
idf.py set-target esp32s3
idf.py menuconfig      # 可选：改 Flash 大小等
idf.py build
idf.py -p COM3 flash monitor

# 基站
cd firmware/base_station
idf.py set-target esp32s3
idf.py build
idf.py -p COM3 flash monitor
```

烧录前**务必修改节点身份**：`firmware/node/main/main.c` 顶部的

```c
#define NODE_ID "node-01"     // 每块节点唯一，纯 ASCII、不含逗号、≤16 字节
```

以及基站工程里的 `BASE_STATION_ID`。网页端、SOS 去重与接力都以这个 ID 为键。

### 2. 看节点本地页面

节点上电后开启开放热点 **`PCB1`**（无密码）。手机连接后浏览器打开 `http://192.168.4.1/`
即可看到定位、速度、航向、卫星数、HDOP、SOS 状态、收发帧与周边节点。

### 3. 启动指挥中心

前置：Python 3.9+；如需公网回传，再装 [cpolar](https://www.cpolar.com/download) 并登录。

```bash
cd server
pip install -r requirements.txt
cp .env.example .env        # 仅在使用 MCP/小智 时才需要填写
python start_system.py      # 或双击 start.bat
```

脚本会拉起：

- HTTP `8000` —— 网页指挥舱，浏览器打开 <http://127.0.0.1:8000>
- TCP `8001` —— 接收 4G DTU 数据
- cpolar 隧道 —— 启动后自动打印 **DTU 应填的公网 IP 与端口**（需先在 cpolar 里配置 `dtu_tcp` 通道）

只想起本地服务、不要公网穿透：

```bash
python server.py
```

### 4.（可选）接入小智 / 大模型语音查询

```bash
cd server
# .env 里填 MCP_ENDPOINT（小智平台签发的 wss 地址）
python mcp_pipe.py mcp_sos.py
```

之后向小智提问「现在有没有人遇险」，模型会调用 `check_sos_status`，返回危险人员、
刚解除危险的人员或「当前全员安全」。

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
   └───────────────────────────────────────── 节点 ID
```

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

服务端会把每个节点按 ID 聚合进 `nodes`，并额外记录 `recently_resolved` / `resolved_time`，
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

## 关键算法

**NMEA 解析与坐标校正**：解析 GGA/RMC，正确处理 `strsep` 对空字段（`,,`）的分割，
并把 `DDMM.MMMMM` 转成十进制度——少了这一步地图上会出现「纬度 3424°」这种无效坐标。

**多级滤波**：海拔 3 阶滑动平均；经纬度 EMA（α=0.3）；速度 EMA（α=0.2）+ 1.5 km/h 静止死区。

**三段式跌倒判决**（核心创新，降低误报）：

```
① 合加速度变化量 diff = |Δx|+|Δy|+|Δz| > 2.5 g   →  标记「疑似撞击」
② 撞击后 1 s 缓冲期结束时，若仍在动 (>0.4 g)       →  判定人为活动，撤销告警
③ 缓冲期后继续观察 5 s（合计 6 s），全程安静        →  判定失能，置位 SOS
```

**SOS 洪泛接力**：`lora_rx_task` 解析 ID 与 SOS 字段，为每人维护 `is_in_danger`。
某人首次以 `SOS=1` 出现时，把原始帧复制进 `relay_queue`（`relay_count=3`），
`tx_task` 每 5 s 发一次并递减；收到该人的 `SOS=0` 后清除状态，使其可再次触发。
每个节点跑同样的逻辑，求救帧因此在未知节点分布下自动向外扩散，无需预设路由。

**前端离线渲染**：无外网环境下用 Canvas 自绘雷达图与轨迹图，Haversine 公式算球面距离、
方位角公式算相对方位，支持双指缩放/单指拖动。

## 实际调试中踩过的坑

这些是本地板上真实踩过的坑，供复刻者少走弯路：

1. **信号全被「闷」在芯片里**——自制板上 SX1268 天线端接了 PE4259 单刀双掷开关。
   必须 `SetDio2AsRfSwitchCtrl(0x9D, 1)`，**并且**用 `TXEN`(47)/`RXEN`(13) 做手动冗余；
   发射前拉高 TXEN，`TxDone` 后**立即拉低以保护功放**。
2. **只靠 USB 供电时无限重启**——射频开启瞬间峰值约 120 mA，电压跌落触发复位。
   固件里把 Wi-Fi 发射功率降到 2 dBm（`esp_wifi_set_max_tx_power(8)`）可显著缓解；
   正式使用请务必接电池或足够余量的 LDO。
3. **收完乱码包后接收机「假死」**——SX1268 的已知硬件行为，收到 HeaderErr/CRCErr 包后
   必须强制重启接收机（代码里 `lora_sx1268_rx_mode()` 重新进入连续接收）。
4. **上电自检**——读取 SyncWord 寄存器 `0x0740`（正常应为 `14 24`），读回 `00`/`FF`
   说明 SPI 没通，固件会直接在串口打印中文排障指引。
5. **Wi-Fi 与 SX1268 抢 SPI**——多任务共享 SPI2，所有寄存器操作都套了互斥量。

## 已知问题与路线图

- [ ] `sdkconfig` 里 `CONFIG_ESPTOOLPY_FLASHSIZE="2MB"` 且未启用 PSRAM，而硬件是 ESP32-S3-N16R8（16 MB Flash / 8 MB PSRAM）。
      当前固件约 860 KB，单 app 分区（1 MB）下能跑通，但**放不下更大页面或后续加功能**，建议改 16 MB 并开启 Octal PSRAM
      （`sdkconfig.defaults` 里加 `CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y`、`CONFIG_SPIRAM=y`）
- [ ] `web_page.h` / `templates/index.html` 里的字体和告警音走外网 CDN，完全离线时会退化，考虑改为内嵌资源
- [ ] 节点身份改为编译期 `#define`，长期应迁移到 NVS + 配网页面
- [ ] 服务端为纯标准库实现，多节点高并发下建议换成 FastAPI + WebSocket 推送
- [ ] 跌倒判决阈值（2.5 g / 0.4 g / 6 s）为经验值，缺少不同体型的实测标定
- [ ] 未做端到端自动化测试，欢迎补充协议解析与接力状态机的单元测试

## 贡献

欢迎提 Issue / PR。请遵循：

- 提交前 `idf.py build` 通过（两个固件工程都要）；
- 不要提交 `.env`、`cpolar.yml`、`sdkconfig`、`build/`、`.venv/` 与任何真实令牌；
- 新增依赖请更新 `server/requirements.txt`；
- 改动通信帧格式时必须同步更新本文档的协议章节与服务端解析。

## 许可证

本项目基于 **GNU General Public License v3.0** 发布，全文见 [LICENSE](LICENSE)。
与立创开源平台登记协议一致。可自由使用、修改、分发；**衍生作品需同样以 GPL-3.0 开源**。

## 致谢

- 立创商城 / 嘉立创 —— 第 11 届立创电子设计大赛与 PCB 打样支持
- Espressif、Semtech、ST、Sensirion、中科微电子 —— 器件与完善的数据手册
- 全国大学生物联网设计竞赛组委会
- 参考规范：[Model Context Protocol](https://modelcontextprotocol.io/)
