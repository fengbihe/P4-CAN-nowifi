# 硬件原理图与 Flash 替换说明

**[SCH_Schematic1_2026-12-01.pdf](SCH_Schematic1_2026-12-01.pdf)** — 完整原理图，3 页：

| 页 | 内容 |
| --- | --- |
| P1 | ESP32-P4NRW32 主机、SPI Flash、晶振、USB、SDIO（无线从机预留，本方案未使用） |
| P2 | 电源链：12V → 5V（LMR38020）→ 3.3V（TPS62902）→ 1.2V（TLV62569，P4 内部 DCDC） |
| P3 | 三路 CAN 收发器 TCAN1044AVDRQ1 ×3、NUP2105L 保护、12V 输入 |

---

## Flash：原理图上是 32MB，可以换小容量

原理图 **U1 = `W25Q256JVEIQ`**（Winbond，256Mbit = **32MB**）。

**固件只需要约 1.1MB，32MB 是大量富余的。** 换小容量可以省成本，
但**有一个封装陷阱，必须先看清楚**。

### 当前封装

从本项目 BOM 读到的实际焊盘：

```
WSON-8_L6.0-W8.0-P1.27-BL-EP
```

即 **WSON-8，6.0 × 8.0 mm，1.27mm 间距，带底部散热焊盘（EP）**。
立创编号 **C2682312**。

### ★ 2MB 在这块板上是实测可行的

**本项目记录里有硬证据**：`esptool flash-id` 曾读出

```
Manufacturer: ef   Device: 4015
```

`EF` = Winbond，`4015` = 2^21 = **2MB（16Mbit）**，3.3V 系列。
这颗 2MB 片**焊在同一块板上并正常烧录、正常运行过**，
固件约 1.1MB，`minimal` 分区（1.3MB APP）放得下。

所以「32MB 换 2MB」在电气和固件层面**没有问题，已经验证过**。

### 但重新采购时要核对封装，不能照型号后缀推

原理图/BOM 上 32MB 那颗的焊盘是 **6.0 × 8.0 mm** WSON-8-EP。
而立创当前在售的 `W25Q16JV` 系列，WSON 封装标的是 **5×6mm**：

| 型号 | 容量 | 立创标注封装 | 立创编号 |
| --- | --- | --- | --- |
| `W25Q256JVEIQ` | 32MB | WSON-8-EP **6×8** | C2682312（原理图当前件） |
| `W25Q32JVZEIQ` | 4MB | WSON-8 **8×6** | item 35322961 |
| `W25Q16JVZPIQ` | 2MB | WSON-8-EP **5×6** | C2456208 |
| `W25Q16JVZPIM` | 2MB | WSON-8 **5×6** | C377853 |
| `W25Q16JVSSIQ` | 2MB | SOIC-8-208mil | C82317 / C131025 |
| `W25Q16JVUXIQ` | 2MB | USON-8-EP 2×3 | C2843335 |

**注意两点，不要据此下结论：**

1. **立创在售型号 ≠ 该型号存在。** 本项目实测跑通的那颗 2MB 片，
   其确切订货型号**没有记录在案**，只有 JEDEC ID `EF 4015`。
   它可能是立创未列的订货码，也可能来自其他渠道。
2. Winbond 在不同容量上的封装后缀命名**不一致**（256MB 用 `E`、32MB 用 `ZE`），
   **不要把 256 直接改成 16 就下单**，`W25Q16JVEIQ` 未必是可采购的型号。

**要确定你手上那颗的确切型号，最直接的两条路：**

- 看芯片表面丝印（Winbond 会印容量/封装码）
- 查当时的采购记录（立创/淘宝/1688 订单）

拿到型号后，用数据手册核对焊盘再复购，比按后缀推可靠。

**第三条路（最可靠）：读早期原理图的 U1 封装。**
本项目另有一版更早的原理图，其 Flash 位标注为「数据存储FLASH **W25Q16**」
（2026-12-01 这版已改成 `W25Q256JVEIQ`，不含该标注）。
**那一版的 U1 footprint 字段，就是当时实测跑通的那颗 2MB 的封装。**
如果你保留了那版原理图或嘉立创 EDA 历史版本，读它的 U1 封装即可定案，
无需猜订货码。

### 三个可选方案

**方案 A：沿用你已验证过的 2MB 片**

最省成本，且**已有实机验证**。编译配置：

```
esp32:esp32:esp32p4:ChipVariant=postv3,FlashSize=2M,PartitionScheme=minimal,
PSRAM=enabled,USBMode=hwcdc,CDCOnBoot=cdc,FlashMode=qio
```

`minimal` = 1.3MB APP + 700KB SPIFFS。固件 1,101,856 B ≈ 1.05 MiB，
**余量约 250KB**。代价：无 OTA 双槽，每次升级留意占用百分比。

**方案 B（不改 PCB 的保险选择）：`W25Q32JVZEIQ`，4MB**

立创标注 WSON-8 8×6，与原理图焊盘同规格，可直接替换。
4MB 对 1.1MB 固件非常宽裕，比 32MB 便宜。编译配置：

```
FlashSize=4M,PartitionScheme=no_ota
```

`no_ota` = 2MB APP + 2MB SPIFFS。想要 OTA 双槽用 `no_fs`（2MB APP ×2）。

**方案 C：保持 32MB 不变**

当前默认配置，余量最大：`FlashSize=32M,PartitionScheme=app3M_fat9M_16MB`。

### 分区方案速查（取自 esp32 core 3.3.12 的 `boards.txt`，非猜测）

| FlashSize | PartitionScheme | APP 容量 | 说明 |
| --- | --- | --- | --- |
| `2M` | `minimal` | 1.3MB | 2MB 片唯一实用选择 |
| `4M` | `no_ota` | 2MB | + 2MB SPIFFS |
| `4M` | `no_fs` | 2MB ×2 | 无文件系统，有 OTA 双槽 |
| `4M` | `default` | 1.2MB | + 1.5MB SPIFFS，余量偏紧 |
| `32M` | `app3M_fat9M_16MB` | 3MB | 本项目当前默认 |

### 下单前必须自己核的一件事

上表的封装对应关系来自立创商品页，**我没有逐一比对焊盘图与 EP 尺寸**。
换件前请下载目标型号的数据手册，确认：

- 8 个引脚的间距与焊盘宽度（1.27mm 间距）
- **底部散热焊盘（EP）的尺寸和是否必须接地**
- 3.3V 供电、133MHz、支持 dual/quad SPI（本固件用 QIO）

尤其 EP：原理图 U1 有第 9 脚 EP，若目标件 EP 尺寸不同，散热与接地都要重新核对。

---

## 其他硬件要点

- **三路 CAN 引脚**：CAN1 BODY = GPIO20/21，CAN2 CHASSIS = GPIO22/23，CAN3 PARTY = GPIO26/27
- **收发器 S/STB 脚经 0Ω 接地**（R11/R12/R14），固定正常模式，固件无使能/待机 GPIO
- **板上没有 120Ω 终端电阻**（已核 BOM）——旁路 T 接必须如此，否则会破坏整车终端
- **USB VBUS 未接入任何电源轨**，只挂 47nF + 1MΩ，所以**只插 USB 不会上电**，必须外部 12V
- **无线从机（SDIO）部分本方案未使用**，Wi-Fi/BLE 已编译期移除

详见 [../README.md](../README.md) §2 与 [../docs/README_MAC.md](../docs/README_MAC.md)。
