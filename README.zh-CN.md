# ZB-GW03 Tasmota 固件

**简体中文** | [English](README.md)

为 ZB-GW03 Zigbee 网关（ESP32 + EFR32MG21 Zigbee 桥 + LAN8720 以太网）定制的 Tasmota 固件。

本仓库同时提供同一硬件的 **ESPHome** 配置 —— 见下方 [ESPHome 版本](#esphome-版本)。

## 特性

- 编译期预设模块模板 `ZB-GW03` 与 GPIO 布局（`USER_TEMPLATE`）
- 通过 EZSP 连接外部 EEPROM（T24C512A）的 Zigbee 桥，信道 11
- 通过 LAN8720 提供以太网（PHY 地址 1，时钟由 GPIO17 输出）
- 启用 mDNS，关闭 MQTT 主机发现
- 时区 UTC+8，移除灯光与 Domoticz 支持
- 27 种语言版本

## 文件

| 文件 | 用途 |
| --- | --- |
| `tasmota32-ZB-GW03-XX.bin` | 用于 OTA 升级或 esptool 烧录 |
| `tasmota32-ZB-GW03-XX.factory.bin` | 合并整片镜像，用于首次串口烧录（写入 0x0） |
| `tasmota32-ZB-GW03-XX.bin.gz` | gzip 压缩固件，仅在 Tasmota 构建脚本产出时存在 |
| `SHA256SUMS.txt` | SHA-256 校验和 |

`XX` 为语言代码：`EN` 英文、`CN` 简体中文、`TW` 繁体中文、`DE` 德文、`FR` 法文，以此类推。

## 烧录

板上有两颗可编程芯片，需要不同的固件。接线、串口与 OTA 烧录、固件文件选择、EFR32 协处理器固件更换，都在烧录说明里：

**📖 [烧录说明（中文）](doc/flashing.zh-CN.md) · [Flashing guide (English)](doc/flashing.md)**

## ESPHome 版本

`esphome/` 下有两套可选的 ESPHome 固件。二者面向同一块板，但需要**不同的 EFR32MG21 镜像** —— 在两者之间切换需要两颗芯片都重刷。

| 模式 | 目录 | 作用 | 文档 |
| --- | --- | --- | --- |
| **Zigbee 串口服务器**（EZSP） | [`esphome/esphome-serial-server`](esphome/esphome-serial-server) | 把 Zigbee 芯片以 UART-over-TCP 形式暴露在 6638 端口，供 Zigbee2MQTT / ZHA 使用 | [EN](esphome/esphome-serial-server/README.md) · [中文](esphome/esphome-serial-server/README.zh-CN.md) |
| **OpenThread 边界路由器**（RCP） | [`esphome/esphome-otbr`](esphome/esphome-otbr) | 在 ESP32 上运行 Thread 协议栈作为边界路由器 —— **实验性**，无 Home Assistant OTBR 集成（无 REST API） | [EN](esphome/esphome-otbr/README.md) · [中文](esphome/esphome-otbr/README.zh-CN.md) |

快速对比：

| | 串口服务器 | OTBR |
| --- | --- | --- |
| EFR32 固件 | `EZSP`（`ncp-uart-hw`） | `ot-rcp`（RCP） |
| UART 波特率 | 115200 | 230400 |
| EFR32 升级 | Web UI 卡片或 telnet 6638 | 不支持 —— 需先刷串口服务器固件再升级 |
| 主机软件 | Z2M / ZHA | 无（自带） |
| 稳定性 | 稳定 | 实验性 |

## 许可证

基于 [Tasmota](https://github.com/arendst/Tasmota)，遵循 GPL-3.0 许可。
