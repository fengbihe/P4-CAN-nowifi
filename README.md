# P4-CAN 低成本无无线方案（No-WiFi / No-BLE）

> **当前版本 `v3.35.3-nowifi-r19`** · 默认 32MB Flash（`app3M_fat9M_16MB`），2MB 方案仍可用
>
> 基于 [06066060606060/P4can-universal-unlock](https://github.com/06066060606060/P4can-universal-unlock) **v3.35.3**（commit `81a4210`）
> 本文档面向开源发布，完整记录本方案相对上游的**全部改动、动机、实现方式与实测结果**。
> 可直接作为衍生仓库的 README 使用。

> **想先搞懂原理？** 另有一份面向普通读者的科普文档，讲清楚 CAN 总线怎么工作、
> 板子到底改了什么、以及车机为什么会反复重启（含真车实测数据与作者纠错记录）：
> **[Tesla CAN Explained](https://github.com/fengbihe/tesla-can-explained)**（中英双语）

---

## 0. 一句话概括

**去掉 Wi-Fi / BLE，用编译期开关代替网页面板，让一块只有 ESP32-P4 + 3 颗 CAN 收发器 + 2MB Flash 的低成本板子，跑起上游的全部车辆功能。**

固件从 1.55MB 降到 **1.10MB**，功能一个不少——因为砍掉的 450KB 全是无线与网页那条链。

---

## 1. 为什么要做这个方案

上游方案假定硬件是「ESP32-P4 + ESP32-C6/C5 无线从机 + 32MB Flash」的成品板，所有功能通过
`192.168.4.1` 网页面板配置。这带来三个成本：

| 上游依赖 | 成本 |
| --- | --- |
| ESP32-C6/C5 模块 | 额外器件 + SDIO 布线 + 从机固件维护 |
| 32MB Flash | 比 2MB 贵 |
| 网页配置 | 每次改设置要连 Wi-Fi、开浏览器 |

如果你的板子**本来就没有无线模块**（例如自制板只画了 P4 + 收发器），上游固件会卡在
「车型未选择」的配车模式，**CAN 永远不会初始化**——因为选车型的唯一入口是网页。

本方案解决两件事：
1. **把配置从"运行期网页写入"改成"编译期代码开关"**，没有网页也能配车；
2. **砍掉常供电的无线器件，把整机电流降到约一半**——见 §1.5 的计算。

### 适用场景

- 自制 ESP32-P4 板，没有 C6/C5
- 想要 STM32 那种「改 `#define` → 编译 → 烧录」的工作流
- 不需要 OTA、不需要手机 App

### 不适用场景

- 需要网页面板实时调参（本方案 Wi-Fi 已编译期移除）
- 需要 OTA 双槽（2MB 的 `minimal` 分区只有单 app 槽）

---

## 1.5 ★ 为什么去掉 Wi-Fi/BLE：功耗，而不只是"板子没模块"

**这是本方案的核心动机。** 板子**只要通着电就无法真正休眠**——固件里的
"vehicle CAN sleep" 只是逻辑状态，MCU 始终 400MHz 全速运行，收发器 S 脚硬件接地也无法待机。
既然通电期间待机电流降不下去，**办法就是砍掉耗电的器件**。

> **【实测修正】车辆闲置约 15 分钟后整车断电，12V 随之切断，板子跟着掉电。**
> 所以"无法休眠"只发生在**车醒着的时段**（含闲置到休眠前最长约 15 分钟）；
> 车完全休眠后板子不耗电。早期版本假设的"12V 常电、停放期间持续耗电"**不成立**，
> 下面按"停放一周"做的推算已作废，仅"车醒着"两行仍然有效。

上游方案里最耗电的不是 P4，而是**那颗额外常供电的 ESP32-C6/C5**。
只要 Wi-Fi AP 开着，它的射频就长期处于接收态。

### 数据手册依据

| 器件 | 工况 | 电流 | 出处 |
| --- | --- | --- | --- |
| ESP32-C6 | Wi-Fi RX (HT20) | **78 mA** @3.3V | C6 数据手册 v1.6 Table 5-7 |
| ESP32-C6 | Wi-Fi TX 峰值 | 252–354 mA | 同上 |
| ESP32-C6 | Modem-sleep, CPU 运行 160MHz | 38 mA | Table 5-10 |
| ESP32-P4 | 400MHz 双核 WAITI，外设时钟全开 | **56 mA** | P4 数据手册 v0.7 Table 5-7 |
| ESP32-P4 | 400MHz 双核 while(1)，外设全开 | 112 mA | 同上 |
| ESP32-P4 | 400MHz 双核 32 位数据访问 | 150 mA | 同上 |
| TCAN1044A | 隐性（总线空闲）typ | **4.5 mA** @5V | TI 数据手册 Supply current |
| TCAN1044A | 显性（发送中）typ | 45 mA | 同上 |

> P4 数据手册注明：访问 flash/PSRAM 时电流会更高。
> 收发器只在**自己发送**时才进入显性；持续接收不增加自身供电电流，所以常驻按隐性 4.5 mA 计。

### 计算模型

假设（**非实测，需自行验证**）：

- P4 负载分配：静止时本方案 60 mA / 上游 75 mA（多出 hosted 驱动 + WiFi 栈 + WebServer）；
  行车时 130 mA / 145 mA。落在数据手册 56–150 mA 区间内。
- C6 在 softAP 常开、无客户端时按 **85 mA** 计（RX 78 mA + 从机 CPU 开销）。
- 电源效率：12V→5V 取 0.85，5V→3.3V 取 0.88。
- 三路收发器均按隐性 4.5 mA @5V。

### 结果

| 场景 | 本方案 @12V | 上游 @12V | **降幅** |
| --- | --- | --- | --- |
| **车醒着·静止**（寄生电流场景） | **28.7 mA** | 65.4 mA | **≈ 56%** |
| 行车中（约 8200 帧/秒） | 54.4 mA | 91.2 mA | ≈ 40% |

**【已作废】早期按"车醒着·静止"外推的停放耗电（每天 0.69 / 1.57 Ah、每周 4.8 / 11.0 Ah、
"停放一周相差约 6 Ah"）假设了 12V 常电，前提错误，不再成立。**
车闲置约 15 分钟后断电，板子掉电不耗电；实际耗电只累积在"车醒着"的时段
（行驶 + 每次闲置到休眠前的最长约 15 分钟）。上表"车醒着·静止 / 行车中"两行的
**电流值**仍然有效，可用于估算醒着时段的耗电。

### 三点必须说清楚

1. **这是计算估算，不是实测。** 射频部分有数据手册支撑，P4 的负载分配是估算。
   实际值请在 12V 输入串电流表测量，分别记录"车醒着静止"和"行车中"两个状态。
2. **省电的大头是删掉 C6 这颗芯片**，不是固件优化。P4 侧节省的 10–20 mA 只是次要项。
3. **通电期间两个方案都不会真正休眠**，但**车闲置约 15 分钟后会切断 12V，板子随之掉电**，
   所以完全休眠期间的寄生电流为零，不需要额外硬件断电。
   本方案的意义是：**在车醒着、必须供电的时段，把代价降到约一半。**

---

## 2. 硬件方案

> **完整原理图（3 页 PDF）与 Flash 换小容量的封装核对说明：**
> **[hardware/README.md](hardware/README.md)** ·
> [SCH_Schematic1_2026-12-01.pdf](hardware/SCH_Schematic1_2026-12-01.pdf)
>
> 原理图上 U1 是 32MB，但**固件只要约 1.1MB，2MB 已实机验证可行**。
> 换小容量前请先看那份说明里的封装核对表——Winbond 不同容量的封装后缀命名不一致，
> 照着 32MB 的型号改数字下单会踩坑。

### 2.1 实测验证过的器件

| 位号 | 型号 | 说明 |
| --- | --- | --- |
| U15 | **ESP32-P4NRW32** | QFN-104，片内 32MB PSRAM，**无片内 Flash** |
| U1 | **W25Q256JVEIQ（32MB）** | WSON-8-EP 6×8。**可换 2MB，已实机验证**——见 [hardware/README.md](hardware/README.md) |
| U3/U7/U8 | **TCAN1044AVDRQ1** ×3 | 5V CAN FD 收发器，VIO=3.3V |
| U6 | LMR38020 | 12V → 5V |
| U4 | TPS62902 | 5V → 3.3V |
| U5 | TLV62569 | 5V → 1.2V（P4 内部 DCDC） |

> **注意**：上游 README 推荐 SN65HVD230，本板用的是 TCAN1044A。两者 TXD/RXD 引脚兼容，
> 但 TCAN1044A 是 5V 器件带独立 VIO，**S 脚（静默控制）经 0Ω 接地 = 固定正常模式**，
> 固件没有任何收发器使能/待机 GPIO。

### 2.2 三路 CAN 引脚

| 物理总线 | TWAI | TX | RX | P4 焊盘 |
| --- | --- | --- | --- | --- |
| CAN1 BODY | 0 | GPIO20 | GPIO21 | 22 / 23 |
| CAN2 CHASSIS | 1 | GPIO22 | GPIO23 | 24 / 25 |
| CAN3 PARTY | 2 | GPIO26 | GPIO27 | 55 / 56 |

焊盘→GPIO 对照来自 ESP32-P4 数据手册 Table 2-1。

**一个上游的坑**：`pin_config.h` 里 `CAN_CHASSIS_TX/RX` 写的是 **50/49**，与多数板子不符。
但固件在 CAN 初始化前会调用 `p4CanGpioLoadAtBoot()`，用 NVS 或
`p4CanGpioDefaultsPure()`（`{20,22,26}/{21,23,27}`）**无条件覆盖**，所以实际生效的是 22/23。
本方案的 `CFG_CAN_*` 开关排在覆盖之后，不会被冲掉。

### 2.3 USB

USB-C 的 D+/D− 经 22Ω 接 **GPIO24/GPIO25**（P4 的 USB FS PHY），即
**USB Serial/JTAG**，用于烧录与日志。高速 USB 引脚（pad 49/50）未使用。

⚠️ **USB VBUS 未接入任何电源轨**（只挂 47nF + 1MΩ），所以**板子必须外部供电**，
只插 USB 不会上电。这是自制板常见的"插上没反应"原因。

---

## 3. 快速开始

### 3.1 环境

```bash
brew install arduino-cli
arduino-cli core install esp32:esp32@3.3.12
```

### 3.2 编译

```bash
./scripts/build.sh postv3      # 芯片 v3.00 及更新
./scripts/build.sh prev3       # 芯片 v3.00 之前
```

默认已按 **32MB / `app3M_fat9M_16MB`** 配置。等价 FQBN：

```
esp32:esp32:esp32p4:ChipVariant=postv3,FlashSize=32M,PartitionScheme=app3M_fat9M_16MB,
PSRAM=enabled,USBMode=hwcdc,CDCOnBoot=cdc,FlashMode=qio
```

> **2MB 原装片仍然可用**：把 `FlashSize=2M,PartitionScheme=minimal` 传进去即可，
> 代价是无 OTA 双槽、余量约 207KB。本方案最初就是为 2MB 片做的，
> 后来换 32MB 片是为了留出余量，功能本身不需要。

> `USBMode=hwcdc` + `CDCOnBoot=cdc` 是**硬性要求**，主 `.ino` 里有 `#error` 检查。

### 3.3 烧录

```bash
./scripts/flash.sh postv3 --no-stub
```

**`--no-stub` 在本板是必需的**：用默认 stub flasher 会报
`Write failed, the written flash region is empty`，改走 ROM loader 才写得进去。
代价是慢一些（1.1MB 约 45 秒）。

日常更新只烧应用（保留 NVS）：

```bash
esptool.py --chip esp32p4 -p /dev/cu.usbmodem101 -b 460800 \
  --no-stub --before default_reset --after hard_reset \
  write_flash --flash_mode dio --flash_freq 80m --flash_size 32MB \
  0x10000 P4-CAN-Universal-v3.35.3.OTA.REV3.X.bin
```

> 2MB 片把 `--flash_size` 改成 `2MB`。**端口名每次先 `ls /dev/cu.usbmodem*` 确认**，
> 它会在 `usbmodem101` / `usbmodem1101` 之间变。

### 3.4 烧录地址

| 地址 | 内容 |
| --- | --- |
| `0x2000` | bootloader |
| `0x8000` | 分区表 |
| `0xe000` | boot_app0（OTA 选择位） |
| `0x10000` | 应用 |
| `0x0` | 整片镜像（**会擦掉 NVS**） |

---

## 4. 配置区：关键字对照表

全部开关在 **`user_config.h`**，改完重新编译即可，不需要网页。

**取值约定**：`-1` = 不干预（沿用 Flash/NVS 值）、`0` = 强制关、`1` = 强制开。
**编译期优先于网页**：每次开机在 NVS 加载完成后覆盖一次。

### 4.1 车型与硬件

| 关键字 | 当前值 | 作用 |
| --- | --- | --- |
| `P4CAN_USER_CONFIG` | `1` | 总开关。设 `0` 完全回到上游行为 |
| `CFG_BOOT_PROFILE` | **`5`** | 车型。`1`=Model Y L，`2`=Y Juniper，`3`=Y Legacy，`4`=3 Highland，`5`=3 Legacy。**唯一会写 NVS 的开关** |
| `CFG_TURN_SIGNAL` | `1` | `1`=有拨杆，`2`=无拨杆。**选 Highland(4) 时必填**，否则编译报错 |
| `CFG_CAN_BODY_TX/RX` | `-1` | 默认 20/21 |
| `CFG_CAN_CHASSIS_TX/RX` | `-1` | 默认 22/23 |
| `CFG_CAN_PARTY_TX/RX` | `-1` | 默认 26/27 |
| `CFG_CAN_LISTEN_ONLY` | **`0`** | `1`=只收不发（台架首测建议），`0`=正常收发 |

### 4.2 任务开关（本方案的核心）

| 关键字 | 当前值 | 作用 |
| --- | --- | --- |
| `CFG_ENABLE_WIFI_WEB` | **`0`** | 跳过 esp-hosted 初始化、不建 web 任务。**省下约 450KB** |
| `CFG_ENABLE_BLE_TASK` | **`0`** | 不建 S3XY BLE 任务 |
| `CFG_ENABLE_USB_LOGGER` | `1` | USB CAN 日志（文本行协议） |

### 4.3 车辆功能

| 关键字 | 当前值 | 作用 | 底层机制 |
| --- | --- | --- | --- |
| **`CFG_CHINA_RESTORE`** | **`1`** | **FSD 档总闸** | CAN2 `0x331` 的 `data[0]` 低 6 位 → `0x1B`(SELF_DRIVING) |
| `CFG_AUTO_LANE_CHANGE` | **`1`** | 自动变道（打灯变道） | `0x293` `data[3]` 低 2 位 → 1，重算校验和 |
| `CFG_AUTO_BLINKER` | **`1`** | 自动转向灯 | NOA 变道时自动打灯 |
| `CFG_TLSSC` | **`1`** | 红绿灯/停车标志控制 | `0x3FD` mux0 bit38/39 → 1 |
| `CFG_REAR_SEAT_HEAT` | **`1`** | 后座加热配置改写（r19） | `0x7FF` mux2 `GTW_rearSeatHeaters` bit10 → 1 |
| `CFG_STEER_HEAT` | **`1`** | 方向盘加热配置改写（r19） | `0x7FF` mux2 `GTW_steeringHeaterEnabled` bit33 → 1 |
| `CFG_SUMMON_HEARTBEAT` | **`0`** | 召唤心跳覆盖 —— **r10 起关闭**，见下方说明 | `0x3F8` `data[0]` bit2-3 |
| `CFG_SUMMON_HEARTBEAT_VALUE` | `3` | 心跳值 0..3（开关关闭时不生效） | 上游未文档化各值含义 |
| `CFG_LAB_MENU` | **`1`** | LAB 总闸 | **召唤解锁的前置条件** |
| `CFG_R79_UNLOCK` | `-1` | EU/R79 解锁。**`-1` 是"不干预"不是"关"** | `0x3FD` mux1：bit19 **无条件清 0**、bit47 在 `hw3=false` 时强制 1。NVS 默认 `hw3=false`，所以**实际处于解锁态** |
| `CFG_NAG` / `CFG_NAG_MODE` | `-1` | 方向盘扭力提示抑制 | |
| `CFG_TLSSC_HIGHWAY_GATE` | `-1` | 实验性 `0x238` 高速门控 | |
| `CFG_ISA_SUPPRESS` | `-1` | ISA 提示音抑制 | |
| `CFG_FSD_VISUAL` | `-1` | FSD 可视化（**会干扰 AP 与泊车**） | |
| `CFG_CONTINUOUS_AP` / `_METHOD` | `-1` | 连续 AP。手势：1=拨杆双击 2=滚轮单击 3=滚轮双击 | |
| `CFG_SMARTSHIFT` | **`1`** | 自动换挡 | **Model 3 Legacy 实测无效**：拒绝码 `NO_CANDIDATE`，本车缺 `0x255`/`0x12B`/`0x678` |
| `CFG_PREHEAT` | `-1` | 电池预热 | |
| `CFG_ULC_NO_CONFIRM` | `-1` | 免确认变道（上游注明 EU 无效） | |
| `CFG_AUTO_LANE_CHANGE_BUS` | `-1` | 0x293 发到哪路：1/2/3，默认 3=两条都发 | |

### 4.3.1 为什么关闭召唤心跳覆盖（r10 起）

它不是"改一个字段"，而是**把车自己发的每一帧 `0x3F8` 整帧复制后重发**——
即使我们设的值与原厂相同也照发。上游注释原文：

> mirrors **every** valid stock 0x3F8 frame, **even when the selected raw value already matches**

三个问题：

1. 闸门只有 `labMenuEnabled && 拓扑有效`，**没有档位、车速、召唤是否激活的任何条件**
   → P 档停车什么都不做时也在持续复制，`0x3F8` 总线流量翻倍
2. 0/1/2/3 四个值全试过，`applied` 3400+、`blocked` 0，帧确实发出去了，
   **召唤距离一点没变**
3. 上游 CHANGELOG 有 11 处标注 Summon Range 未验证

**收益为零、害处有明确嫌疑，所以关掉。**
关闭不影响召唤/泊车本身——那由 `CFG_CHINA_RESTORE` 解锁。

### 4.4 ★ 最重要的一条：`CFG_CHINA_RESTORE`

**这是自动泊车和召唤的总闸，不是三个独立功能。**

```c
// service_settings.h
out.data[0] = (out.data[0] & 0xC0u) | 0x1Bu;   // DAS_autopilotConfig → SELF_DRIVING
```

`0x331` 是车辆判断自身自动驾驶能力档位的帧。改成 `0x1B` 后，车认为自己具备 FSD 档能力，
**自动泊车、召唤、TLSSC 这些才会出现**。上游默认关闭，网页里在 Service 区。

> 本方案开发过程中曾误判「项目没有泊车功能」——因为搜 `autopark` 搜不到。
> 实际它不叫这个名字，而是通过抬高能力档位间接放开。**这是本方案最关键的一条发现。**

---

## 5. 当前启用状态与实测结果

### 5.1 已实测确认有效（实车）

| 功能 | 结果 |
| --- | --- |
| 打灯变道（自动变道 + 自动转向灯） | ✅ 有效 |
| 自动泊车 | ✅ 有效（开 `CFG_CHINA_RESTORE` 后） |
| 召唤 | ✅ 有效（同上） |
| 三路 CAN 通信 | ✅ 行车实测约 8,200 帧/秒 |

### 5.2 已启用但未逐项实车验证

TLSSC、R79/EU 解锁对中国版 200.x 是否生效（所有公开实测都是 EU 车）。
召唤 ±85m 效果**已证伪于本车**：开关关闭前后距离无变化，见 §4.3.1。

### 5.2.1 ★ 车机重启：r14 实测改善

**修复前**（日志 `20261127-223758`）：205 次改写里漏发 2 次（≈0.98%），
两次都在约 12 秒后引发车机重启。

**r14 实测**（日志 `20261129-181147`，累计 5205 次改写）：

| 指标 | 结果 |
| --- | --- |
| 漏发（锁忙 / 闸门） | **0 / 0** |
| 故障标志次数 | **0** |
| 改写失败 | **0** |
| P档限流丢弃（全部 / 仅P档） | 0 / 0 |
| 息屏误判被拦下 | **840 次** |

按修复前约 1% 的漏发率，5205 次本该出现约 50 次漏发，**实际 0 次**。
`息屏误判拦下=840` 说明 r14 新增的"UI 停更但无故障标志就不灌帧"保护真的在挡事——
旧版会把这些全当成重启去白灌帧。

**必须标注的边界**：该段日志里 TX epoch 未推进、bus-off=0，
**epoch 失配那条漏发路径没有被触发过**。
0 漏发是在"总线健康"条件下取得的，不能推断所有场景都不漏。
长时间停放、休眠唤醒、下车返回等场景仍未采到足够样本。

### 5.2.2 ★ r16：单次持锁 + 冷启动抢发（实测）

r16 采纳社区实测方法（`baicyber/P4can-No-Reboot` 的 rebootfix）并补了两处：

- **单次持锁发送**（新增 `canTxTwaiTransmitRelaxed()`）：不再比对 RX 时捕获的旧 epoch，
  恢复/重装插进「收→发」之间不再丢帧
- **去掉 `p4CanAllRunning()` 前置条件**：原判据要求三条总线全在线且 CAN3 收过帧
  （`p4CanExtraFresh`），冷启动后 CAN3 未起前会把补发一起挡住，而 MCU 采样恰恰在那之前
- **冷启动抢发**：本次上电未见过 UI 帧期间保持 10Hz，直到 MCU 启动完成
- **休眠闸门**：`recoverySleeping` 置位时无条件停发，避免打扰整车休眠

**r16 实测**（日志 `20261206-233951`，57 秒全量流）：

| 指标 | 值 |
| --- | --- |
| 漏发（锁忙/闸门） | **0 / 0** |
| 故障标志次数 | **0**（自上电以来车机未置故障标志） |
| TX epoch | **1→1**，bus-off/停转/恢复全 **0** |
| 0x3F8 空档 | **无 >1.5 秒**（该窗口车机未重启） |
| 冷启动抢发帧数 | **6** |
| 首帧 UI 时刻 | 上电后 **5.171 秒** |
| 休眠闸门拦下 | 0 |

**冷启动抢发只发出 6 帧**（窗口 5.171 秒、10Hz 本应约 50 帧）。
`回放失败=0、让位=0`，说明不是被锁挡住，而是**有效抢占窗口只剩约 0.5–0.6 秒**——
CAN2 上线比 MCU 首帧 UI 晚，抢占被压到启动窗口的尾巴上。这一项仍待优化。

### 5.3 编译数据

```
应用固件  1,098,866 B / 1,310,720 B (83.8%)   余量 207 KB
静态 RAM    155,560 B /   327,680 B (47%)
```

**功能开关不改变固件大小**——所有功能代码都已链接进去，开关只是运行期标志。
唯一的增长来源是上游新增模块（3.35.3 的 Lighting 约 3KB）。

---

## 6. 相对上游的全部代码改动

> 以下为**完整清单**，可用 `diff -r` 对上游 `81a4210` 复核。
> 除新增文件外，**没有删除或改写任何上游原有逻辑**，所有插入点都在 `#if` 内或为追加调用。

| 文件 | 类型 | 改动内容 |
| --- | --- | --- |
| `user_config.h` | **新增** | 配置区，纯 `#define`；含版本标识 `P4CAN_NOWIFI_REV` |
| `user_config_apply.h` | **新增** | 生效逻辑，5 个 `static inline` 函数 |
| `eap_anti_restart.h` | **新增（原样移植）** | 来自上游 PR #15（合并进 `tlssc-fix` 分支），**逐字节未改** |
| `eap_replay_task.h` | **新增（本项目原创）** | 独立回放任务：闸门优先、总线存活判据、故障标志判据、早开窗、原因码、总量上限；r15/r16 加冷启动抢发与休眠闸门 |
| `heat_enable.h` | **新增（r19）** | 后座/方向盘加热配置改写：只翻 `0x7FF` mux2 两个配置位，不注入任何请求 |
| `sru_pure.h` / `sru_runtime.h` | **新增（r18，仓库所有者）** | 坐标类改写模块，自带 NVS 开关与诊断。**见下方安全提示** |
| `can_core.h` | 修改（r16） | 新增 `canTxTwaiTransmitRelaxed()`：单次持锁、不做 epoch 失配判定 |
| `sketch.yaml` | **新增** | arduino-cli 工程文件，固定 `default_fqbn` |
| `P4-CAN-Universal-v3.35.3.ino` | 修改 | 配置区钩子、任务开关、版本打印、`eapNrLoad()`、新模块 include |
| `can_usb_logger_task.h` | 修改 | `LOGGER DIAG`（现 **91 字段**）与 `LOGGER SET` 运行期调参 |
| `can_runtime.h` | 修改 | 防重启观察/回放调用、故障标志挂钩、加热与坐标模块挂钩 |
| `service_settings.h` | 修改 | **漏发修复**：5ms 有界等待、epoch 快照补救、P档限流豁免、r16 单次持锁与目标总线判据 |
| `p4can_forward.h` | 修改 | 新增函数前向声明 |
| `vehicle_logic.h` | 修改 | 配合上述钩子的声明调整 |

> **安全提示（`sru` 模块）**：该模块把「车认为的手机位置」替换成「车自己的 GPS」，
> 从而绕过遥控移动时"操作者须在车近旁"的距离约束。**当前实现缺少"召唤正在进行 /
> 车已停稳"的判据**，开关一旦打开会在行驶中持续改写；且该约束是无人状态下遥控
> 移动车辆时的安全保证。使用前请自行评估风险，仅限封闭场地。

> 精确行数请用 `diff -r` 对上游 `81a4210` 复核。
> **除新增文件外，没有删除或改写任何上游原有逻辑**——
> 所有插入点都在 `#if` 内、或为追加调用、或为闸门条件的等价放宽（P档豁免那一处）。

### 6.1 主程序的 10 处钩子

| 位置 | 插入内容 | 为什么必须在这里 |
| --- | --- | --- |
| 文件头 | `#include "user_config.h"` | 配置区入口 |
| include 末尾 | `#include "user_config_apply.h"` | 必须最后，依赖前面所有全局量 |
| `p4NetworkPrepare()` 处 | `#if P4UCFG_WEB_ENABLED` | 关闭时完全跳过 esp-hosted |
| NVS 车型探测**之前** | `p4UserCfgApplyProfile()` | 启动流程要先读到车型，晚了就进配车模式 |
| `p4CanGpioLoadAtBoot()` **之后** | `p4UserCfgApplyCan()` | 该函数会覆盖引脚，必须排在它后面 |
| `preheatMenuLoad()` 之后 | `p4UserCfgApplyFeatures()` + `ApplyTaskGates()` | 所有 `xxxLoad()` 已完成，且早于 `if(labMenuEnabled)` 分支 |
| 3 处 web 启动点 | `#if P4UCFG_WEB_ENABLED` | 不建 web 任务 |
| `BOOT OK` 之后 | `#if P4UCFG_USBLOG_ENABLED` | 不启动 USB 日志任务 |
| `loop()` | `p4UserCfgMaintain()` | 每秒自愈（见 §7.2） |
| `setup()` | `eapNrLoad()` | 防重启缓存加载（见 §7.3） |

### 6.2 编译期安全护栏

`user_config.h` 末尾有 5 条 `#error` / `#warning`，防止配出"烧进去悄悄不生效"的组合：

- Highland 未指定转向变体 → `#error`（上游 `vehicleProfileSave()` 会校验失败）
- 召唤开启但 LAB 未开 → `#error`（`summonHeartbeatOverrideApply()` 内部强制校验）
- 关网页且车型为 0 → `#warning`（设备将无任何可用接口）
- 关网页且关 USB 日志 → `#warning`（无输出通道）
- 取值越界 → `#error`

---

## 7. 各项改动：问题、原理、实现

### 7.1 无无线时无法进入 CAN 工作状态

**问题**：上游启动流程中，若 NVS 无有效车型 → 进入 `PROFILE SETUP MODE`，
只启动 Wi-Fi/Web，**不初始化 CAN**。而选车型的唯一入口是网页。没有无线模块 = 死锁。

**实现**：`p4UserCfgApplyProfile()` 在 NVS 探测**之前**，用上游自带的
`vehicleProfileSave(id, topology, turn)` 把编译期车型写入 NVS。
语义与网页选车型完全一致；**已一致时不重复写**，避免 Flash 磨损。

```c
if (readOk && haveId == wantId && haveTurn == resolvedTurn) return true;  // 不写
return vehicleProfileSave(wantId, wantTopology, wantTurn);
```

### 7.2 召唤覆盖在 CAN 恢复后被静默清零

**问题**：上游把召唤心跳覆盖设计为 RAM-only：

```c
// vehicle_logic.h
// Deliberately RAM-only: every boot and CAN full-recovery starts disabled.
```

`can_runtime.h` 的恢复流程里调用 `summonHeartbeatOverrideResetUnderTxBarrier()` 清零。
配置区只在开机灌一次 → **行车中一旦发生 CAN 恢复，召唤就永久失效**。

**实现**：在主 `loop()`（原本空闲，每 1000ms 一次）里做周期性自愈：

```c
static inline void p4UserCfgMaintain() {
  if (!labMenuEnabled) return;
  bool enabled; /* 读 summonHeartbeatOverrideEnabled */
  if (!enabled) summonHeartbeatOverrideApply(true, v);   // 重新灌入
}
```

**为什么放 `loop()` 而不是恢复流程里**：`summonHeartbeatOverrideApply()` 自己会取
`canTxBarrierMutex`，在已持锁的恢复流程中调用会**死锁**。

### 7.3 每次上电都要手动重启中控屏

**问题**：`chinaRestoreEcho()` 是**被动**的——只在车发出 `0x331` 时才改写一帧回发。
上游认为 **MCU 只在自己启动那一刻锁存一次 DAS 配置**，若那一刻总线上没有改过的 `0x331`，
就锁存"禁用"状态，于是每次上电都要手动重启屏幕。

> **本项目的实测修正**：单一"启动锁存"模型解释不了全部现象。目前最自洽的是**两阶段模型**：
> **启动瞬间只信第一帧**，**运行期则是最新值覆盖 + 跳变检测**。
> 它同时解释了"付费用户从不重启""漏一拍就重启""重启后功能有时在有时不在"。
> **但"启动只信第一帧"这一条没有直接测量证据，标注为假设。**
> 详见 [Tesla CAN Explained](https://github.com/fengbihe/tesla-can-explained) 第 7 章。

**来源**：上游 PR #15（`baicyber/fix/eap-anti-restart`）。
**注意它合并进的是 `tlssc-fix` 分支，不是 `main`**——作者先把 base 从 main 改成 tlssc-fix 才合并。
PR 正文里作者自己写着 "Not yet verified on a vehicle"。
本方案**原样移植** `eap_anti_restart.h`（逐字节未改），另新增独立任务 `eap_replay_task.h`（见 §7.4）。

**实现**：
1. 观察到 stock `0x331` → 打补丁 → 缓存进 NVS（`features/eapFrame`，每次上电最多写一次）
2. 开机 `eapNrLoad()` 读回缓存
3. CAN B 服务循环里 `eapNrTick()`，以 **10Hz 回放 60 秒**（上限 600 帧）
4. 车自己发出新鲜 `0x331`（2 秒内）→ **立刻让位**，回到被动模式

**安全性**（移植前逐行审查过）：
- 非阻塞取 TX 屏障（`xSemaphoreTake(..., 0)`），拿不到即计"让位"返回，**不死锁**
- 走标准 `p4CanSendFrame()`，沿用全部现有闸门（administrative hold / USB passive /
  三路就绪 / epoch 匹配 / Summon 准入）
- 只在 `chinaRestoreEnabled` 打开时工作，只发 CHASSIS

**已知行为**：缓存要跑车一轮才学到。**烧完第一次上电仍可能需要重启屏**，第二次起才免。
整片烧（`0x0`）会擦掉 NVS 从而丢缓存，所以日常更新建议只烧应用（`0x10000`）。

### 7.4 ★ 漏发修复（r13–r14）：四条路径与对应改动

实测确立的因果链：**漏发一拍 → 车机只看到原厂值 → 判为配置跳变 → 置故障标志
（`0x346` 状态 3→4、`0x3F8` 两位清零）→ 标志清除后精确 10 秒 → 有序重启**。
且**标志持续秒数 = 连续漏发次数**。

| # | 漏发路径 | 修法 | 状态 |
| --- | --- | --- | --- |
| 1 | **P档限流丢卒保车**：上游在 P/召唤状态下队列 >14 帧就丢弃非 R79 注入（D/R/N 恒放行）。这解释了为什么"只有 P 档坐着等才重启" | 这一帧**豁免** `twaiNonSummonAdmissionOpen()`。它只有 1 帧/s ≈250µs、占空 0.025%，对 R79 队列压力可忽略；其余注入仍受原限流保护 | r13 已修 |
| 2 | **抢锁失败即放弃**：`xSemaphoreTake(...,0)` 抢不到就静默 return，连计数都没有 | 改 **5ms 有界等待**，失败计 `chinaRestoreSkipBusy` | r13 已修 |
| 3 | **epoch 快照自身失败**：`canTxEpochSnapshot()` 内部也是 take(0)，抢不到返回 0，于是 `epoch!=0` 判定失败 | 已持锁时**直接读锁内权威值**补救，计 `chinaRestoreEpochZero` | r13 已修 |
| 4 | **驱动层 R79 预约占位**：R79 pending 时直接拒绝普通帧，**与队列深度无关** | 需要应用层有界重试 | **未修** |

r14 另给主动回放加了两个保护：

- **总线存活闸门**：CAN2 近 2 秒无帧就不补发。旧版在深度休眠的 227.9 秒里
  以 10Hz 往死总线灌帧 → 无人 ACK → 无限重传 → bus-off，
  **是在制造它要解决的问题**
- **故障标志判据**：UI 停更 ≠ 重启（也可能是息屏）。现在要求"UI 停更"**且**
  45 秒内见过故障标志才开强制窗口。实测拦下 **840 次**误判

**第 4 条为什么还没修**：驱动只在"队列满"那个分支里 `vTaskDelay(1)` 重试，
其余分支立即返回。所以有界等待只能救队列满，救不了 R79 预约。
而且那是上游**有意设计的优先级机制**（CHANGELOG v3.33.5：
"Reject ordinary admission while a valid R79 is pending"），
应用层重试等于跟它抢时间片，需要谨慎设计而不是简单绕过。

---

### 7.5 ★ 坐标类改写模块（r18，仓库所有者）

**它解决什么**：遥控召唤/泊车时，车会用「手机位置」和「车自己的 GPS」算距离，
超过阈值（EU 约 6 m、本车观察约 15–35 m）就自行停车。若手机定位精度不足
（地下车库常有 10–30 m 误差），该功能实际上用不了。

**机制**：

```
0x309 UI_locationStatus        车自己的 GPS   （坐标来源）
0x3DB UI_phoneLocationStatus   车认为的手机位置（被换写的目标帧）
0x3DC 目标点                    只读，用于 goalM
```

两条帧的坐标位布局相同：**lat `0|28`、lon `28|29`，有符号 1e-6 度，小端位序**。
本模块把 `0x3DB` 的 lat|lon 段（bit 0..56）换成 `0x309` 的车坐标，其余位
（byte7 精度、`0x3DC` 目标点）完全不动，让车认为手机就在车旁边。

**实现**（`sru_pure.h` 纯函数 + `sru_runtime.h` 运行时）：

- **反应式换写**：收到原厂 `0x3DB` 就抄下模板、换坐标、立即回发（`modified` 计数）
- **10 Hz 心跳**：持续重发「模板 + 最新车坐标」（`hb` 计数），让车一直认为手机在旁
- **闸门**：`sruOn` 开关（NVS `features/sruOn`）、非 YL、非 USB 被动、无管理员挂起、
  目标总线在线、**休眠期不灌帧**；心跳另需「5 秒内收到过原厂 `0x3DB`」与「车坐标新鲜」
- **诊断**：`goalM`（车到目标点距离，停车时≈0）、`stockM`（原厂手机距离）、`hb`、`modified`
- **原厂 deadman（松手即停）不绕开**

**实测踩过的坑（重要）**：`0x3DB` 在两条总线上是**不同报文**——
CAN2 CHASSIS 是真手机位置（1 Hz），CAN1 BODY 是同名假帧（2 Hz，解出 0~1° 的假坐标）。
只按 ID 过滤会被 CAN1 的假帧以更高速率冲掉模板，导致心跳发错总线、错载荷。
**必须按「总线 + ID」联合过滤**（同 `0x331` 的 CAN2/CAN3、`0x228` 的 CAN1/CAN2）。
`0x3DC` 还有 `lat = -91°` 的"无目标点"哨兵帧，须当无效值处理。

> **安全提示**：本模块绕过的是「遥控移动时操作者须在车近旁」的距离约束，
> 而该约束是无人状态下遥控移动车辆时的安全保证。
> **当前实现缺少「召唤进行中 / 车已停稳」的判据**，开关一旦打开会在行驶中持续改写
> `0x3DB`，可能影响手机钥匙在位判定、离车自动落锁等非召唤功能。
> 使用前请自行评估风险，仅限封闭场地；建议先补上召唤状态判据再上路。

### 7.6 ★ 后座 / 方向盘加热配置改写（r19）

**它解决什么**：车上装了后座加热与方向盘加热硬件，但配置位是关的，
车机上没有按钮。

**机制**：硬件类型位与功能开关位是两回事。实测本车原始载荷：

| 配置位 | 位置 | 本车值 | 含义 |
| --- | --- | --- | --- |
| `GTW_frontSeatHeaters` | `0x7FF` mux2 bit 9 | **1** | 前座有件（KONGSBERG_LOW_POWER） |
| `GTW_frontSeatHeatersEnabled` | `0x7FF` mux6 bit 62 | **1** | 前座已启用 → **能热** |
| `GTW_rearSeatHeaters` | `0x7FF` mux2 bit 10 | **0** | 后座无件 ← 关在这 |
| `GTW_steeringHeaterEnabled` | `0x7FF` mux2 bit 33 | **0** | 方向盘加热未启用 ← 关在这 |
| `GTW_steeringHeaterType` | `0x7FF` mux7 bit 60 | **2** | 非 0，说明装了件 |

**前座是对照组**：它和后座用的是**同一条请求消息** `0x273 UI_vehicleControl`
（`UI_frontLeftSeatHeatReq` / `UI_rearLeftSeatHeatReq` 等），差别只在 carConfig 的位。

**实现**（`heat_enable.h`，自包含）：

- 收到原厂 `0x7FF` mux2 时，把 `GTW_rearSeatHeaters` bit10、
  `GTW_steeringHeaterEnabled` bit33 置 1 后回发
- **只改这两个位**，硬件类型位、精度位、校验位原样保留
- **不注入任何请求**——按钮出现后由车机自己发 `0x273` 与 `UI_vehicleControl2`
  的 `UI_steeringWheelHeatReq`
- 原厂位已是 1 时不重复发；闸门与单次持锁与 `chinaRestoreEcho` 相同
- 开关 `CFG_REAR_SEAT_HEAT` / `CFG_STEER_HEAT`；诊断计数 `heatTxOk / heatTxFail /
  heatSkipGate / heatRearPatch / heatSteerPatch`

**验证要点**：先看 `heatRearPatch`/`heatSteerPatch` 是否在涨（说明改写发出），
再看车机按钮是否出现；若按钮不出现，说明还有别的闸门
（例如 `GTW_rearSeatHeaterType` 也需非 0，或需车机重新读一次配置）。

---

## 8. 诊断：`LOGGER DIAG`

本方案没有网页，所有运行期状态通过 USB 文本协议读取。新增命令 `LOGGER DIAG`
（**纯追加，不影响上游原有协议**）：

```
@DIAG,summon,<启用>,<值>,<已应用>,<被拦>,<发送失败>,
      tx,<CAN1接受>,<CAN1拒绝>,<CAN2接受>,<CAN2拒绝>,<CAN3接受>,<CAN3拒绝>,
      restore,<启用>,<成功>,<失败>,
      stock,<原厂心跳值>,<有效>,
      eap,<缓存有效>,<回放成功>,<回放失败>,<让位>,<本轮帧数>,
      shift,<启用>,<拒绝码>,<安全带要求>,
      ui,<强制窗口>,<UI停更ms>,<原厂帧龄ms>,<未发原因码>,
      r79,<hw3标志>,<profile支持>,<bit18策略>,<成功>,<失败>,<末次发送龄ms>,
      crskip,<漏发-锁忙>,<漏发-闸门>,
      shed,<P档限流丢弃-全部>,<仅P档>,
      gwhy,<闸门漏发原因码>,
      rec,<TX epoch>,<bus-off>,<停转>,<恢复启动>,<重启成功>,
      ep0,<epoch快照失败次数>,
      seen,<收到0x331总数>,<DLC异常数>,<末次异常DLC>,
      gap331,<0x331静默>15s重开窗次数>,
      preboot,<早开窗次数>,
      fault,<故障标志次数>,<息屏误判拦下>,<标志龄ms>
```

**字段索引**（按逗号分割，0 起算；旧固件字段少，解析要容错）：

| 索引 | 含义 |
| --- | --- |
| 2..6 | 召唤覆盖：开关 / 值 / 已应用 / 被拦 / 发送失败 |
| 8..13 | 三路发送：CAN1 接受·拒绝 / CAN2 / CAN3 |
| 15..17 | China Restore：开关 / 改写成功 / 改写失败 |
| 19,20 | 原厂心跳值 / 有效 |
| 22..26 | eap 回放：有缓存 / 成功 / 失败 / 让位 / 本轮帧数 |
| 28..30 | 自动换挡：开关 / 拒绝码 / 安全带要求 |
| 32..35 | UI 停更ms / 强制窗口 / 原厂帧龄ms / 未发原因码 |
| 37..42 | R79：hw3 / profile支持 / bit18策略 / 成功 / 失败 / 末次发送龄ms |
| **44,45** | **改写漏发：锁忙 / 闸门** ← 最重要的两个数 |
| 47,48 | 上游 P档限流丢弃：全部 / 仅P档 |
| 50 | 闸门漏发原因：1管理员挂起 2USB被动 3CAN未全运行 4epoch失配 5帧过期 |
| 52..56 | TX epoch / bus-off / 停转 / 恢复启动 / 重启成功 |
| 58 | epoch 快照返回 0 的次数（已补救） |
| 60..62 | 收到 0x331 总数 / DLC异常数 / 末次异常DLC |
| 64 | 0x331 静默 >15s 后重开窗次数 |
| 66 | 早开窗次数（总线活着但 0x331 停 >3s） |
| 68..70 | 故障标志次数 / 息屏误判拦下 / 标志龄ms |

判读要点：

| 现象 | 含义 |
| --- | --- |
| `已应用=0` 且 `被拦=0` | 从没收到过 stock `0x3F8`（车可能休眠） |
| `已应用=0` 但 `被拦>0` | 收到了但闸门没开 |
| `CAN2 接受>0` | 固件确实在往总线发帧 |
| `restore 成功>0` | FSD 档覆盖帧已发出 |
| `eap 回放成功>0` | 开机回放在工作，不需要重启屏 |
| **`crskip` 任一 >0** | **出现漏发 —— 按实测约 12 秒后车机可能重启** |
| `fault 次数` 增长 | 车机已置故障标志；若随后 UI 停更即为真重启 |
| `fault 息屏误判拦下` 增长 | UI 停更但无标志 → 判为息屏，已避免白灌帧（正常现象） |
| `rec epoch` 跳变 | TX 世代推进，会让改写失配漏发 |
| `seen DLC异常 >0` | 收到非 6 字节的 `0x331`，改写被丢弃 |
| `r79 成功` 持续增长 | R79 在发帧（本车实测 4–8 帧/s）。**注意 `-1` 不等于关闭** |

配套的采集/诊断脚本见 `scripts/capture_can.py`。

---

## 9. 已知限制与坑

| 项 | 说明 |
| --- | --- |
| **无 OTA** | `minimal` 分区只有单 app 槽；且无 Wi-Fi |
| **无文件系统** | 固件不使用 FFat/SPIFFS，看板是 PROGMEM 内嵌 |
| **通电期间无低功耗休眠** | 代码里的 "vehicle CAN sleep" 只是**逻辑状态**（静默 5 秒后不再当故障），MCU 始终全速运行；收发器 S 脚硬件接地，无法待机。**但车闲置约 15 分钟后切断 12V，板子掉电，完全休眠期间不耗电** |
| **stub flasher 写不进** | 本板必须 `--no-stub` |
| **USB-JTAG 间歇连不上** | 约一半概率 `Failed to connect`，重试即可 |
| **`pin_config.h` CHASSIS 50/49** | 与实际接线不符，靠运行期覆盖纠正 |
| **Flash 余量** | 32MB 方案余量充足；2MB / `minimal` 方案余量约 207KB，每次升级留意占用百分比 |

### 供电建议（寄生电流）

**【实测修正】车辆闲置约 15 分钟后整车断电、12V 切断**，板子随之掉电，
完全休眠期间不耗电。因此"接常电会持续耗电"的旧说法不成立，
**通常不需要再改从手套箱 USB 取电**。

若你的取电点确实是**不受休眠控制的常电**（个别车型/接线如此），才需要硬件断电：
推荐从手套箱 USB 取 5V（随车休眠断电）。
但注意：`+5V` 轨挂着 U6 的输出电感 L2，直接并入会**反灌 U6**。
稳妥做法是**拆掉 L2**（或 U6 本身）再注入 5V，下游 3.3V/1.2V/收发器供电完全不受影响。

**另一个由此而来的重要事实**：板子每次随车掉电再上电都是**冷启动**，
NVS 缓存重新加载、防重启回放窗口重新打开——
"每次上车/唤醒"都会经历一次启动锁存竞态，这正是短途返回时重启集中的原因之一。

---

## 10. 复现与验证

```bash
# 1. 编译（默认 32MB）
./scripts/build.sh postv3
# 期望：应用固件约 1,101,856 bytes（r14）

# 2. 确认改动量（对上游 81a4210）
diff -r <upstream> firmware/P4-CAN-Universal-v3.35.3
# 期望：仅 4 个新增文件 + 4 个文件少量追加

# 3. 烧录后看启动日志
# 期望：
#   USER_CONFIG: Wi-Fi/Web disabled, esp-hosted not initialized
#   USER_CONFIG: boot profile forced to 5
#   CAN1 BODY TWAI0 TX20 RX21 NORMAL: ESP_OK
#   CAN2 CHASSIS TWAI1 TX22 RX23 NORMAL: ESP_OK
#   CAN3 PARTY TWAI2 TX26 RX27 NORMAL: ESP_OK
#   @HELLO,2,v3.35.3-nowifi-r14
```

**可重复编译**：`build.sh` 导出 `SOURCE_DATE_EPOCH`（取源码最新 mtime），
固定固件内嵌的 `__DATE__`/`__TIME__`，保证**同目录、同源码 → SHA256 不变**（已实测两次全量重编一致）。

⚠️ **两个边界**：
- 换目录编译时，固件内嵌的 `__FILE__` 绝对路径长度改变，SHA 随之不同
  （实测同一份源码在两处编译相差 40 字节）。复现校验请在相同路径下进行。
- 正因为固件内嵌编译者本机路径（`/Users/<用户名>/...`），
  **建议只发布源码、不发布预编译 `.bin`**，避免泄露目录结构。GPL 本来也要求提供源码。

---

## 11. 安全声明

本固件会向车辆 CAN 总线**主动注入帧**，可能影响转向、变道、召唤等实际动作。

- 首次实车请在**空旷、低车速、无其他车辆**的场地，手扶方向盘随时接管
- 台架首测建议 `CFG_CAN_LISTEN_ONLY 1`（只收不发）
- **编译通过 ≠ 功能正确**，所有车辆行为需自行验证
- 部分功能依赖车辆自身具备相应能力与订阅，固件不能凭空创造功能

---

## 12. 许可与致谢

- 上游项目：**GNU GPL v3 or later**，本衍生方案沿用同一许可
- `eap_anti_restart.h` 来自上游 PR #15（`baicyber/fix/eap-anti-restart`），原样移植，版权归原作者
- 感谢上游作者及社区贡献者

> 上游仓库根目录未提供 LICENSE 文件，仅子模块内有 `automatic_shift/LICENSE`
> 与 `third_party/tinycrypt/LICENSE-ESP-IDF`。开源发布时建议补齐完整 LICENSE 文本。
