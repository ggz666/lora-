# 硬件资料

本目录存放 PCB 制板文件与硬件说明。**复刻前请先读完「制造注意事项」**，这块板是 433 MHz 射频板，走线和净空不是随便改的。

## 文件

```
hardware/
└── gerber/
    └── Gerber_PCB1_2026-12-10.zip   # 嘉立创 EDA 专业版导出的整包 Gerber（含钻孔、钢网、飞针测试数据）
```

### 板子基本情况（从 Gerber 解析）

| 项目 | 值 | 来源 |
| --- | --- | --- |
| 板尺寸 | **62.0 mm × 54.0 mm** | `Gerber_BoardOutlineLayer.GKO`，格式 `FSLAX45`、单位 `MOMM` |
| 层数 | **2 层**（Top / Bottom） | 只有 `Gerber_TopLayer.GTL` + `Gerber_BottomLayer.GBL` |
| 元件位号 | 193 个位号（含测试点） | `FlyingProbeTesting.json` |
| 钻孔 | PTH 通孔 + NPTH 非金属化 + 过孔，分开三个 DRL | `Drill_*.DRL` |
| 设计工具 | 嘉立创 EDA 专业版 v3.2 | GKO 文件头 `EasyEDA Pro` |

尺寸 62 × 54 mm 正好是**标准工牌/证件卡**的尺寸区间（常见 85.6×54 mm 名片、54×86 mm 竖版），
这也是本作品「平时当工牌戴、出事才救命」的物理基础。

### zip 内的层文件对照

| 文件 | 含义 |
| --- | --- |
| `Gerber_TopLayer.GTL` / `Gerber_BottomLayer.GBL` | 顶层 / 底层线路 |
| `Gerber_TopSilkscreenLayer.GTO` / `Gerber_BottomSilkscreenLayer.GBO` | 顶层 / 底层丝印 |
| `Gerber_TopSolderMaskLayer.GTS` / `Gerber_BottomSolderMaskLayer.GBS` | 顶层 / 底层阻焊 |
| `Gerber_TopPasteMaskLayer.GTP` | 顶层钢网（只有贴片面有） |
| `Gerber_BoardOutlineLayer.GKO` | 板框外形 |
| `Drill_PTH_Through.DRL` / `Drill_NPTH_Through.DRL` / `Drill_PTH_Through_Via.DRL` | 金属化孔 / 非金属化孔 / 过孔 |
| `Gerber_DocumentLayer.GDL`、`Gerber_DrillDrawingLayer.GDD` | 文档层与钻孔图（不参与生产） |
| `FlyingProbeTesting.json` | 飞针测试坐标数据（嘉立创 SMT 用） |
| `PCB下单必读.txt` | 嘉立创官方下单说明链接 |

## 打样与贴片

1. 打开 <https://www.jlc.com/> → PCB 下单 → 上传 `Gerber_PCB1_2026-12-10.zip`。
2. **板厚、板层、表面处理要自己确认**：Gerber 里只有外形和线路，不含工艺参数。以下是常用建议，
   不是原始下单参数：
   - 层数 2 层、板厚 1.6 mm（想更薄便于塞进卡套可用 1.0 mm）、阻焊任意色、沉金或喷锡均可
   - 射频走线阻抗由线宽+板厚决定，**换板厚会改变阻抗**，换厚度后建议用嘉立创阻抗计算器复核
3. SMT 贴片：用 zip 里的 `FlyingProbeTesting.json` 可走嘉立创 SMT，元件以实际 BOM 为准
   （完整采购清单见 [`docs/design.md`](../docs/design.md) 第 5.2 节）。

## 制造注意事项（射频板，必读）

1. **433 MHz 天线区域严禁铺铜、严禁走线**。天线下方与周边保持净空，否则发射效率骤降、
   通信距离直接腰斩——这比调参更能显著影响距离。
2. **天线不要贴着金属工牌卡套或工牌夹**。金属会强烈吸收/失谐 433 MHz 天线，这是「工牌形态」
   最大的射频代价：卡套请用塑料或皮革，天线一侧留出至少 5 mm 空隙。
3. **PE4259 射频开关**是收/发通路的必经之路，焊盘小、易虚焊。虚焊的典型现象是
   「SPI 正常、寄存器能读、但发不出去也收不到」，对应固件里 `TXEN/RXEN` 与 `DIO2` 的配置。
4. **电源部分留余量**：+22 dBm 发射瞬时电流约 120 mA。只用 USB 供电时会出现电压跌落导致
   芯片反复复位，务必按设计接上锂电池与 ME6211 稳压，或临时在固件里把 Wi-Fi 功率降到 2 dBm。
5. **IP2312 充电电路**首次上电前先用万用表确认电池极性与 3.3 V 输出，避免烧主控。
6. **I2C 上拉**：LIS2DW12(0x18) 与 SHTC3(0x70) 共用 I2C0(GPIO39/40)。若读不到器件，
   先确认上拉电阻与地址（LIS2DW12 的 SDO 接法会改变地址为 0x18/0x19）。
7. 键盘帽/外壳：本项目 PCB 已按工牌尺寸设计，但**外壳与卡套未包含在本仓库内**，
   需要自己 3D 打印或采购；建议天线侧开窗。

## 与固件引脚的对应关系

引脚定义以固件为准，改板后请同步修改 `#define`：

- 节点：[`firmware/node/main/lora_sx1268.h`](../firmware/node/main/lora_sx1268.h)、
  [`firmware/node/main/main.c`](../firmware/node/main/main.c)
- 基站：[`firmware/base_station/main/main.c`](../firmware/base_station/main/main.c)

完整引脚表见根目录 [README.md](../README.md#硬件组成与引脚)。
