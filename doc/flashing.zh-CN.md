# ZB-GW03 ESP32 烧录说明

**简体中文** | [English](flashing.md)

本文说明 ZB-GW03 以太网网关（ESP32 + EFR32MG21）的固件烧录方法，覆盖**首次串口烧录**、**OTA 升级**、**固件文件选择**以及 **EFR32 Zigbee 协处理器固件更换**。

适用于 ZB-GW03 v1.3 / v1.4（PCB 丝印 `ZB-GW03-V1.4`）。其他版本请先核对焊盘位置。

---

## 目录

1. [先确认要烧哪颗芯片](#1-先确认要烧哪颗芯片)
2. [硬件与工具准备](#2-硬件与工具准备)
3. [接线（ESP32 串口）](#3-接线esp32-串口)
4. [进入下载模式](#4-进入下载模式)
5. [方式一：Flash Download Tool（Windows 图形界面）](#5-方式一flash-download-toolwindows-图形界面)
6. [方式二：esptool 命令行（推荐）](#6-方式二esptool-命令行推荐)
7. [方式三：ESPHome](#7-方式三esphome)
8. [固件文件怎么选](#8-固件文件怎么选)
9. [烧录后验证](#9-烧录后验证)
10. [OTA 升级](#10-ota-升级)
11. [烧录 EFR32MG21（Zigbee 协处理器）](#11-烧录-efr32mg21zigbee-协处理器)
12. [常见问题](#12-常见问题)
13. [备份与回滚](#13-备份与回滚)
14. [参考](#14-参考)

---

## 1. 先确认要烧哪颗芯片

板上有两颗可编程芯片，**固件完全不同、烧录方式也完全不同**，混用会直接导致设备不启动：

| 芯片                            | 作用                                           | 固件形态                    | 烧录方式                                         |
| ----------------------------- | -------------------------------------------- | ----------------------- | -------------------------------------------- |
| **ESP32-D0WD-V3**（4 MB Flash） | 主控，跑 Tasmota / ESPHome，负责以太网、Wi-Fi、串口转发      | `.factory.bin` / `.bin` | 串口（本文第 5、6 节）或 OTA                           |
| **EFR32MG21**（Silicon Labs）   | Zigbee 协处理器，跑 EmberZNet，提供 EZSP 或 Thread RCP | `.ota` / `.gbl`         | EFR32 bootloader（本文第 11 节），**不能用 ESP32 工具烧** |

判断依据（很实用）：**文件大小约 300 KB、文件名以 `.bin.ota` 或 `.gbl.ota` 结尾的，是 EFR32 固件**，不要拖进 ESP32 的烧录工具。

三种 ESP32 固件形态的差异：

|           | Tasmota                        | ESPHome 串口服务器    | ESPHome OTBR    |
| --------- | ------------------------------ | ---------------- | --------------- |
| 主机软件      | 自带 Web UI，Z2M / ZHA 连 6638     | Z2M / ZHA 连 6638 | 自带 Thread 边界路由器 |
| EFR32 固件  | EZSP（EmberZNet 6.7.10，EZSP v8） | EZSP             | Thread RCP      |
| EFR32 波特率 | 115200                         | 115200           | 230400          |
| 成熟度       | 稳定                             | 稳定               | 实验性             |

> ⚠️ 串口服务器与 OTBR 两种模式要求 **EFR32 使用不同的固件和波特率**。在两者之间切换时，ESP32 与 EFR32 **两颗芯片都要重刷**，只刷一颗无法工作。

---

## 2. 硬件与工具准备

**必需**

- USB 转 TTL 串口模块，**必须支持 3.3V 电平**（CP2102、CH340、FT232 均可），并能输出 3.3V
- 杜邦线若干（**长度 ≤ 20 cm**，过长在高波特率下容易传输不稳定）
- 排针 + 电烙铁：**焊盘必须焊上排针再接线**。多次遇到客户直接用杜邦线顶在焊盘上导致下载失败
- 十字螺丝刀 / 撬片：拆开外壳露出 PCB

**软件（任选其一）**

- [Flash Download Tool](https://www.espressif.com.cn/zh-hans/support/download/other-tools)（Windows 图形界面，见第 5 节）
- `esptool`（命令行，跨平台，见第 6 节）
- ESPHome（见第 7 节）

USB 转 TTL 模块长这样（注意丝印 `3V3 / TXD / RXD / GND`）：

![USB 转 TTL 模块](images/usb-ttl-adapter.png)

---

## 3. 接线（ESP32 串口）

拆开底盖露出 PCB，在右侧调试焊盘上接线：

![ZB-GW03 v1.4 接线示意](images/zb-gw03-v1_4-wiring.png)

| 网关焊盘   | USB 转 TTL | 说明                  |
| ------ | --------- | ------------------- |
| `GND`  | `GND`     | 必须共地                |
| `TX0`  | `RXD`     | **交叉**：网关 TX 接模块 RX |
| `RX0`  | `TXD`     | **交叉**：网关 RX 接模块 TX |
| `IO0`  | `GND`     | 仅在进入下载模式时短接，烧完必须断开  |
| `3.3V` | `3.3V`    | 可选，见下方供电说明          |

**供电**：优先用网关自带的 USB 口供电（图中"插上电源"处）。小体积 USB 转 TTL 模块的 3.3V 输出往往带不动 ESP32 的 Wi-Fi 峰值电流，会出现反复 brownout 复位、烧录中途断开。用板载 USB 供电时，串口模块只接 `GND / TX0 / RX0` 三根线即可。

**电平**：ESP32 是 3.3V 器件。不要使用只有 5V 输出的模块，也不要把模块跳线打到 5V。

---

## 4. 进入下载模式

顺序很重要，**必须先短接 IO0，再上电**：

1. 用杜邦线或跳线帽把 `IO0` 与 `GND` 短接（图中红框"GND 和 IO0 短接"）。
2. 插上 USB 供电。此时 ESP32 采样到 IO0 为低电平，进入 download mode，**不会运行原有固件**。
3. 开始烧录。

> 如果先上电再短接 IO0，芯片已经启动完成，**不会**进入下载模式，烧录一定失败。需要断电重来。

**烧录完成后**：断开 `IO0` 与 `GND`，重新上电，设备才会从新固件启动。指示灯亮起表示启动正常。

---

## 5. 方式一：Flash Download Tool（Windows 图形界面）

### 5.1 下载

从乐鑫官网下载页获取"Flash 下载工具"：

![乐鑫下载页](images/flash-tool-download.png)

<https://www.espressif.com.cn/zh-hans/support/download/other-tools>

### 5.2 选择芯片类型

打开工具，`ChipType` 选 **ESP32**，`WorkMode` 选 **develop**，`LoadMode` 保持 **uart**，点 OK：

![选择 ESP32 / develop](images/flash-tool-chip-type.png)

### 5.3 填文件、填地址

![烧录参数设置](images/flash-tool-config.png)

- 第一行勾选固件文件（如 `tasmota32-ZB-GW03-CN.factory.bin`），**地址填 `0`**
- `SPI SPEED` 保持 **40 MHz**，`SPI MODE` 保持 **DIO**
- 勾选 **DoNotChgBin**（不改写固件内的 flash 参数，保持镜像原样）
- `COM` 选实际串口（设备管理器里确认，如 `COM5`）
- `BAUD` 建议 **460800**。默认 921600 在杜邦线较长或模块质量一般时容易失败，失败就降到 115200
- 其余选项保持默认

### 5.4 开始烧录

点 **START**，等待进度条走完、状态变为绿色的 **FINISH**：

![烧录完成](images/flash-tool-finish.png)

右侧 `DETECTED INFO` 出现 `flash devid 4016h / QUAD;32Mbit / 40 MHz` 说明工具已正确识别 4 MB Flash。若这里一直是空白且左侧停在"等待同步信号"，见[第 12 节](#12-常见问题)。

---

## 6. 方式二：esptool 命令行（推荐）

命令行更适合批量、可脚本化，也方便先备份。

```bash
pip install esptool
```

### 6.1 先备份整片 Flash（强烈建议）

原始固件一旦被擦除无法找回。首次烧录前先完整备份 4 MB：

```bash
esptool --chip esp32 --port COM5 --baud 460800 read_flash 0x0 0x400000 zb-gw03-backup.bin
```

- Linux / macOS 端口为 `/dev/ttyUSB0` 或 `/dev/ttyACM0`，Windows 为 `COM3`、`COM5` 等
- 4 MB 全片读取大约需要 1–7 分钟，属正常
- 备份文件请妥善保存，回滚时要用（见[第 13 节](#13-备份与回滚)）

### 6.2 擦除并写入合并镜像

```bash
esptool --chip esp32 --port COM5 erase_flash
esptool --chip esp32 --port COM5 --baud 460800 write_flash 0x0 tasmota32-ZB-GW03-CN.factory.bin
```

- `erase_flash` 是可选步骤。写入 `0x0` 的 factory 合并镜像本身会覆盖 bootloader、分区表和应用区，但擦一次能避免旧分区残留导致的奇怪问题
- 每条命令执行前，如果芯片已经跑起来了，需要**重新进入下载模式**（断电 → 短接 IO0 → 上电）
- 上传到 100% 后会有几秒无输出，esptool 正在校验，**不要中断**

### 6.3 只写应用镜像的情况

如果设备已经是 safeboot / OTA 布局、只想换应用（`*.bin`，非 factory），用：

```bash
esptool --chip esp32 --port COM5 --baud 460800 write_flash 0x10000 tasmota32-ZB-GW03-CN.bin
```

地址 `0x10000` 与固件的分区表绑定。不确定布局时，**老老实实写 `0x0` 的 factory 镜像**最安全。

---

## 7. 方式三：ESPHome

仓库内两套 ESPHome 配置：

| 模式               | 目录                                                                  | 说明                    |
| ---------------- | ------------------------------------------------------------------- | --------------------- |
| Zigbee 串口服务器     | [`esphome/esphome-serial-server`](../esphome/esphome-serial-server) | 6638 端口透传，供 Z2M / ZHA |
| OpenThread 边界路由器 | [`esphome/esphome-otbr`](../esphome/esphome-otbr)                   | 实验性                   |

首次烧录（已接好串口、处于下载模式）：

```bash
cd esphome/esphome-serial-server
esphome run zb-gw03.yaml
```

ESPHome 会让你选择串口或 OTA，选串口即可，烧录地址由 ESPHome 自动分配。

也可以打开 <https://web.esphome.io>（Chrome / Edge），用浏览器直接烧录首次固件，无需本地安装 ESPHome。

> ⚠️ **不要把 ESPHome 编译出的 `firmware.bin` 用 Flash Download Tool 写到 `0x0`。** ESPHome 的产物是应用镜像，依赖独立的 bootloader（`0x1000`）、分区表（`0x8000`）和 NVS（`0xe000`）。手工烧录时必须按这四个地址分别写入，或者干脆用 `esphome run` / `web.esphome.io` 让它自己处理。

烧录成功后即可改用 OTA（见第 10 节），把焊的线拆掉。

> 串口服务器这一套固件额外带 `efr32_ota` 组件：Web UI 上会出现 **EFR32MG21 firmware upgrade** 卡片，可以直接上传 `.ota` 升级 Zigbee 协处理器，不必拆机接串口（见 [11.2](#112-方式-a经-esphome-串口服务器推荐)）。该能力只存在于本项目 Release 的固件里，自己用上游 ESPHome 编的没有。

---

## 8. 固件文件怎么选

| 文件名                       | 典型大小     | 内容                         | 适用场景                                        |
| ------------------------- | -------- | -------------------------- | ------------------------------------------- |
| `*.factory.bin`           | 1.5–2 MB | bootloader + 分区表 + 应用，合并镜像 | **首次串口烧录，地址 `0x0`**                         |
| `*.bin`                   | 1–2 MB   | 仅应用镜像                      | OTA / Web UI 上传；safeboot 布局下也可串口写 `0x10000` |
| `*.bin.gz`                | 更小       | gzip 压缩的应用镜像               | 仅 OTA                                       |
| `*.bin.ota` / `*.gbl.ota` | ~300 KB  | EFR32MG21 协处理器固件           | EFR32 bootloader（第 11 节）；Tasmota 下可在升级页直接上传（11.4） |

补充说明：

- 实际文件名可能与截图不一致，**以实际固件为准**
- 拿到 `gz` / `tar` / `zip` / `rar` 先解压，不要直接烧压缩包
- 语言版本看文件名后缀：`EN` 英文、`CN` 简体中文、`TW` 繁体中文、`DE` 德文、`FR` 法文……
- `SHA256SUMS.txt` 可用于校验下载完整性
- Tasmota 版本的模块模板、GPIO 布局、Zigbee 与以太网参数都在编译期写死，**烧完不需要手工配模板**

---

## 9. 烧录后验证

1. 断开 `IO0` 与 `GND`，重新上电。
2. 指示灯亮起 / 闪烁。

**Tasmota**

- 首次启动会开一个名为 `tasmota-XXXXXX-XXXX` 的 Wi-Fi 热点，连上后访问 <http://192.168.4.1> 填写 Wi-Fi
- 插上网线时，以太网口 DHCP 获取 IP，可在路由器列表中找到
- 串口日志波特率 115200

**ESPHome**

- 浏览器访问 `http://zb-gw03.local`（或网口 IP）打开 Web UI
- 串口服务端口 `6638`，ESPHome OTA 端口 `3232`

**Zigbee 侧**

- Z2M / ZHA 用 `tcp://<IP>:6638`（Z2M）或 `socket://<IP>:6638`（ZHA）连接，适配器类型 `ezsp`，波特率 115200
- 能读到协调器版本信息，说明 EFR32 固件也正常

---

## 10. OTA 升级

**Tasmota**：Web UI → *Firmware Upgrade* → 上传 `*.bin`（**不要**上传 `factory.bin`）。带 `.bin.gz` 时也可直接用。同一个页面也用于上传 EFR32 的 `.ota`，Tasmota 会按文件类型区分处理，见 [11.4](#114-方式-c在-tasmota-的升级页面直接升级-efr32)。

**ESPHome**：

```bash
esphome run zb-gw03.yaml     # 选择 OTA
```

或 Web UI 的 OTA 页面（3232 端口）。

**Tasmota safeboot 布局**（带 Matter 等大镜像时使用）：`app0` 2880 KB + `safeboot` 832 KB + `spiffs` 320 KB。此布局下 `Upgrade 1` 会先重启进 safeboot，下载 `.bin` 写入 `app0`，再重启进新固件，Wi-Fi / 模板 / Zigbee 设置全部保留。

> 应用镜像 OTA 只能更新 ESP32 的应用区，**不会**动 EFR32。Zigbee 固件升级请走第 11 节。

---

## 11. 烧录 EFR32MG21（Zigbee 协处理器）

### 11.1 什么时候需要

- 更换 Zigbee 固件类型：EZSP 协调器 ↔ Thread RCP ↔ Zigbee 路由器
- EFR32 固件损坏，Z2M / ZHA 报 `Failed to connect to EZSP` / `ash` 相关错误
- 升级 EmberZNet 版本（Tasmota 只支持 EZSP v8，实测 EmberZNet 6.7.10.0）

EFR32 自带 Gecko Bootloader，通过 UART 上的 **XMODEM** 协议接收 `.gbl` / `.ota` 固件，不需要额外烧录器。

### 11.2 方式 A：经 ESPHome 串口服务器（推荐）

> ⚠️ **必须是本项目 Release 提供的 ESPHome 固件。** EFR32 升级能力不是 ESPHome 自带的：
> `efr32_ota` 是本仓库的本地组件，Web UI 的升级卡片靠 `js_include: addons.js` 注入，
> `uart_tcp` 也是本地 fork（多了 `acquire()/release()`，升级时自动暂停透传）。
> 用上游 ESPHome 自己编译的串口服务器固件，6638 上不会出现 `BL >` 菜单，Web UI 里也没有升级卡片。

**A1：直接在 Web UI 上传（最简单）**

1. 浏览器打开 `http://zb-gw03.local`（或网口 IP），用固件里配置的账号登录
2. 找到 **EFR32MG21 firmware upgrade** 卡片，选择 `.ota` 文件并上传
3. 镜像会先暂存到 ESP32 空闲的 app 分区（本配置上限 1536 kB），随后 EFR32 被复位进 Gecko Bootloader，通过 **XMODEM-CRC** 写入
4. 成功判据是收到 NCP 返回的合法 **ASH RSTACK**——只是"传完"不算成功。进度可看 `GET /api/efr32/ota/status`
5. 升级期间 6638 的透传会自动暂停，结束后恢复，**不需要手动断开 Z2M**

**A2：telnet 6638 + xmodem（手动、调试用）**

前置工具：

```bash
# Debian / Ubuntu
apt-get install telnet lrzsz
# macOS
brew install telnet lrzsz
```

步骤：

1. 在 Home Assistant 的 ESPHome 设备面板里，打开 **Download Mode** 开关，再切换一次 **Zigbee Reset**。模块进入 bootloader。
2. telnet 到 6638 端口，选 `1`（upload gbl）：
   ```
   telnet 192.168.132.225 6638

   Gecko Bootloader v1.9.1.04
   1. upload gbl
   2. run
   3. ebl info
   BL > 1

   begin upload
   C
   ```
3. **另开一个终端**，用 `sx` 发送固件（macOS 用 `lsx`，参数相同）：
   ```bash
   sx -vv -X -b --tcp-client 192.168.132.225:6638 ncp-uart-sw_7.4.3.0_115200.ota
   ```
   传输完成后显示 `Transfer complete`。
4. 回到 telnet 会话 `Ctrl+]` 然后 `quit` 关闭。
5. 在设备面板关闭 **Download Mode**，再切换一次 **Zigbee Reset**，模块从新固件启动。

> 文件名里的 `115200` 是 UART 波特率，必须与 ESP32 侧 UART 配置一致（串口服务器为 115200，OTBR 为 230400）。刷错波特率的固件会导致连不上。

### 11.3 方式 B：把协调器改成 Zigbee 路由器

把 ZB-GW03 当作 Zigbee 路由节点（扩展 mesh 覆盖）而不是协调器：

1. 确认 Home Assistant（ZHA）已不再把该设备当协调器使用
2. 烧入 router 版 ESPHome 配置：`esphome run router-example.yaml`
3. 安装 `lrzsz`（同上）
4. 下载路由器固件：
   ```bash
   wget https://github.com/xsp1989/zigbeeFirmware/blob/master/firmware/ZigbeeBridge_SM-011-signed/Router-Singed/efr32mg21_zigbee_router_6.7.10.ota
   ```
5. 打开 **Download Mode** → 切换 **Zigbee Reset** → 关闭 **Download Mode**
6. telnet 6638，回车后按 `1` 选 `upload gbl`
7. 另一个终端上传：
   ```bash
   sx -vv -X -b --tcp-client 192.168.132.230:6638 efr32mg21_zigbee_router_signed-6.7.10.gbl.ota
   ```
8. 重启模块（`Zigbee Reset` 或 `Restart`）
9. 开启配对模式：设备面板按 **Enable Pairing Mode**；或用回形针按住 USB 口旁边的复位孔内按键
10. 在协调器（ZHA / Z2M）里点"添加设备"，完成入网

### 11.4 方式 C：在 Tasmota 的升级页面直接升级 EFR32

跑 Tasmota 时不用换成 ESPHome。Tasmota 的 **Firmware Upgrade** 页面能识别 `.ota` 文件，并把它通过 UART 交给 EFR32 的 Gecko Bootloader 写入。有两个前提必须满足。

**前提一：必须跑在 Zigbee2Tasmota（Z2T）模式，不能是 UART TCP 模式**

Tasmota 做 Zigbee 网关有两种互斥的用法，升级 EFR32 只能在 Z2T 模式下做：

| 模式 | 模板里的 GPIO 功能 | 客户端怎么连 |
| --- | --- | --- |
| **Zigbee2Tasmota（Z2T）** | `Zigbee Tx` / `Zigbee Rx` | Tasmota 自己管 Zigbee 网络，走 MQTT |
| **UART TCP 透传（Ser2Net）** | `TCP Tx` / `TCP Rx` | Z2M / ZHA 用 `tcp://<IP>:8888` 连 |

如果当前是 TCP 透传模式，直接上传 `.ota` 一定失败。先切回 Z2T：

- 打开 **Configuration → Configure Template**，把标着 `TCP Tx` / `TCP Rx` 的 GPIO 改成 `Zigbee Tx` / `Zigbee Rx`（ZB-GW03 上是 `GPIO2` = Zigbee Tx、`GPIO4` = Zigbee Rx），保存并重启
- 也可以直接把模板恢复成 ZB-GW03 默认模板后再重启

重启后看控制台，应出现 `ZIG:` / `ZbState` 开头的日志，说明 Zigbee2Tasmota 已经接管串口。完全没有这类日志，说明还在透传模式或模板没生效，此时上传照样会报签名错误。

**前提二：Tasmota 版本要够老**

较新版本的 Tasmota 对 Zigbee 模块升级的支持是有问题的（社区记录：*Zigbee module flashing is broken in recent versions of Tasmota*，对应 Tasmota issue #23001）。一直报签名错误时，退回 **v12** 版本再升级，实测可用：`tasmota/v12.2.0`、`v12.3.1`、`v12.4.0`，取其中的 `ETH/firmware/tasmota32-ZB-GW03-XX.bin`（OTA 升级用 `.bin`，串口烧录用同目录的 `.factory.bin`）。

<https://github.com/xsp1989/ZB-GW03_firmware/tree/master/tasmota>

**操作步骤**

1. 先备份配置：**Configuration → Backup Configuration**（后面要恢复）
2. 确认已切到 Z2T 模式并重启（控制台要有 `ZIG:` 日志）
3. 把 `.ota` 文件**下载到本地**。不要把 GitHub 链接填进 OTA URL，那会走 ESP32 的 OTA 流程，直接报 `Upgrade Failed`
4. 打开 **Firmware Upgrade → Upgrade by file upload**，选择 `.ota`，点 **Start upgrade**
5. 等几分钟，期间不要断电。完成后 Tasmota 会自动重启
6. 需要的话恢复第 1 步的配置
7. 看控制台，出现 `ZbState {"Status":0,"Message":"Started"}` 说明模块已用新固件启动
8. **如果设备本来是用 `tcp://<IP>:8888` 给 Z2M 透传的，记得把模板改回 `TCP Tx` / `TCP Rx` 再重启**，否则 Z2M 连不上

**提示 `Upload Failed. Invalid file signature`**

按顺序排查：

1. 是否还停在 UART TCP 模式 —— 切回 Z2T 模式，并确认控制台有 `ZIG:` 日志（前提一）
2. 换 Tasmota 版本 —— 退回 v12 再试（前提二）
3. 部分版本需要在控制台先执行 `Reset 1` 清空设置，再上传才能成功。**执行前务必先备份配置**，升级完再恢复

> ⚠️ `Reset 1` 会清空 Tasmota 设置与 Zigbee 相关数据；更换 EFR32 固件本身也可能清掉协调器网络数据，已配对设备需要重新入网。生产环境操作前先确认能否接受重新配网。

**补充**：如果目标是让 Z2M 使用 `ember` 适配器（新版 Z2M 已弃用 `ezsp` 驱动），EFR32 需要 7.4.x 的 EZSP 固件，如 `ncp-uart-sw-7.4.5.0_115200.ota`（<https://github.com/xsp1989/zigbeeFirmware/tree/master/firmware/ZigbeeBridge_SM-011-signed>）。

以上流程的问题讨论见 <https://github.com/xsp1989/ZB-GW03_firmware/issues/9>。

---

## 12. 常见问题

**一直显示"等待同步信号" / `Connecting....` 无响应**

按顺序排查：

1. 供电是否足够（换板载 USB 供电，别用串口模块的 3.3V 带整板）
2. `TX0` / `RX0` 是否接反（网关 TX → 模块 RX）
3. `IO0` 是否可靠接地（杜邦线松动、焊盘没焊排针是高频原因）
4. 以上都确认无误后：**断开所有电源（串口模块也断开），保持 IO0 接地，再重新上电**

**烧到一半失败 / 校验错误**

- 降低波特率：921600 → 460800 → 115200
- 缩短杜邦线到 20 cm 以内
- 换一根质量好的 USB 线，避免 USB Hub

**烧完不启动、无热点**

- `IO0` 是否还接着 GND —— 必须断开后重新上电
- 是否把应用镜像（`*.bin`）写到了 `0x0` —— 必须用 `*.factory.bin`
- 是否误烧了 EFR32 的 `.ota` 文件
- 接串口看 115200 日志，是否有 boot loop / brownout 信息

**能启动但 Zigbee 连不上**

- EFR32 固件类型与 ESP32 侧不匹配（EZSP vs RCP，波特率 115200 vs 230400）
- 检查 GPIO：Zigbee UART 为 `GPIO4`(RX) / `GPIO2`(TX)，复位 `GPIO13`，Boot `GPIO12`
- Tasmota 下不要套用 `Sonoff_ZBPro.autoconf` 模板，否则 Zigbee 起不来

**Tasmota 上传 `.ota` 报 `Invalid file signature`**

- 见 [11.4](#114-方式-c在-tasmota-的升级页面直接升级-efr32)：先切回 Zigbee2Tasmota（Z2T）模式，再考虑退回 v12 版本

**以太网不通**

- LAN8720，`phy_addr: 1`，50 MHz 时钟由 `GPIO17` 输出，PHY 供电使能 `GPIO16`
- 换网线 / 换交换机口，确认对端 DHCP 正常

---

## 13. 备份与回滚

第 6.1 节备份出的 `zb-gw03-backup.bin` 是整片 4 MB 镜像，可在任何时候写回，恢复成出厂固件：


1. 断电 → 短接 `IO0` 到 `GND` → 上电，进入下载模式
2. 写回：
   ```bash
   esptool --chip esp32 --port COM5 --baud 460800 write_flash 0x0 zb-gw03-backup.bin
   ```
3. 上传到 100% 后会有几秒静默（esptool 在校验），耐心等待，不要拔线
4. 断开 `IO0`，重新上电

> 回滚只恢复 ESP32。若之前已经改过 EFR32 固件，Zigbee 部分仍需按第 11 节刷回对应版本。

---

## 14. 参考

- 乐鑫 Flash 下载工具：<https://www.espressif.com.cn/zh-hans/support/download/other-tools>
- esptool：<https://github.com/espressif/esptool>
- syssi/esphome-zb-gw03 烧录指南：<https://github.com/syssi/esphome-zb-gw03/blob/main/docs/flashing.md>
- syssi/esphome-zb-gw03 路由器改造：<https://github.com/syssi/esphome-zb-gw03/blob/main/docs/router.md>
- gnatali/tasmota32-zbgw03-matter 串口首次安装：<https://github.com/gnatali/tasmota32-zbgw03-matter#first-install-over-serial>
- Tasmota 下升级 EFR32 固件的讨论（含 `Invalid file signature`）：<https://github.com/xsp1989/ZB-GW03_firmware/issues/9>
- ZB-GW03 的 Tasmota 模板与 Zigbee 模块烧录说明：<https://templates.blakadder.com/ewelink_ZB-GW03>
- 知易科技《ZB-GW03 固件烧录说明》（本文接线图与工具截图来源）

---

*本文档基于知易科技原始烧录说明整理，并补充了 esptool 备份/回滚、ESPHome 烧录与 EFR32 协处理器固件更换流程。操作有风险，请自行确认接线后再上电。*
