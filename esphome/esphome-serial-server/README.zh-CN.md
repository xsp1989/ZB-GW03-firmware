# ZB-GW03 · ESPHome UART Serial Server

**简体中文** | [English](README.md)

把 **ZB-GW03**（ESP32 + LAN8720 以太网 + 板载 EFR32MG21 Zigbee 模块）刷成 ESPHome 固件，
让板载 Zigbee 模块以 **UART over TCP（串口服务器）** 的方式暴露到网络上，
从而被 **Zigbee2MQTT (Z2M)**、**ZHA** 等上位机通过网络直连，无需 USB 转串口、无需把网关放在主机旁边。

> 本仓库提供的是「网络串口」方案：Zigbee 协议栈本身仍烧在 EFR32MG21 里（EZSP 固件），
> ESP32 只负责「以太网 → 串口」的透传与复位控制。

---

## 1. 工作原理

```
┌──────────────┐   TCP :6638    ┌───────────────────────┐   UART 115200   ┌──────────────────┐
│  Z2M / ZHA   │ ─────────────► │  ZB-GW03 (ESP32)      │ ──────────────► │  EFR32MG21       │
│  (上位机)     │ ◄───────────── │  ESPHome stream_server│ ◄────────────── │  EZSP 固件        │
└──────────────┘                │  + 以太网 LAN8720      │                 │  Zigbee 协调器    │
                                └───────────────────────┘                 └──────────────────┘
```

- ESP32 侧：ESPHome + `stream_server` 外部组件，把内部 UART 桥接成 TCP 服务（端口 **6638**）。
- 芯片侧：EFR32MG21 跑 EmberZNet（EZSP）固件，作为 Zigbee 协调器。
- 供电与联网：一根网线即可（PoE 版网关由网口供电），同时完成数据通信。

---

## 2. 硬件与引脚映射

| 功能 | ESP32 GPIO | 说明 |
| --- | --- | --- |
| Zigbee UART RX | GPIO4 | 接 EFR32 的 TX，115200 8N1 |
| Zigbee UART TX | GPIO2 | 接 EFR32 的 RX |
| Zigbee nRST | GPIO13 | 低电平有效，复位 EFR32 |
| Zigbee Boot / Download Mode | GPIO12 | 拉低进入 EFR32 的 Bootloader（刷固件用） |
| Zigbee Reset Button | GPIO34 | 按下 → 退出下载模式并复位 Zigbee |
| 以太网 MDC | GPIO23 | LAN8720 |
| 以太网 MDIO | GPIO18 | LAN8720 |
| 以太网 REF_CLK | GPIO17 (OUT) | 时钟输出模式 |
| 以太网 PHY Power | GPIO16 | PHY 供电使能 |
| 状态 LED | GPIO15 | 反相，ESPHome `status_led` |
| 绿色指示灯 | GPIO14 (LEDC) | 可调亮度，反相 |

- 主控：**ESP32**（`esp32dev`，4 MB Flash，Arduino 框架）
- 网口：**LAN8720**，`phy_addr: 1`
- 主机名：`zb-gw03.local`

---

## 3. 网络服务与端口

| 服务 | 端口 | 用途 |
| --- | --- | --- |
| `stream_server` | **6638** | Zigbee 串口透传（Z2M / ZHA 连接此端口） |
| ESPHome API | 6053 | Home Assistant 原生集成（已启用加密） |
| OTA | 3232 | 后续无线升级固件 |
| mDNS | — | 广播 `_tcp` 服务 `zb-gw03`，附带 `radio_type=ezsp`、`baud_rate=115200` |

mDNS TXT 记录内容：

```
service: _tcp  port: 6638
name=zb-gw03  version=1.0  radio_type=ezsp  baud_rate=115200  data_flow_control=software
```

---

## 4. 快速开始

### 4.1 准备环境

- ESPHome **≥ 2023.12.5**（配置里 `min_version` 已声明）
- 首次烧录需要 USB-TTL 或板载 USB（视硬件版本），接线：3V3 / GND / TX / RX，并把 ESP32 拉进下载模式

### 4.2 编译并烧录 ESP32 固件

```bash
# 在本目录下执行
esphome run zb-gw03.yaml
```

首次建议先 `esphome compile zb-gw03.yaml` 并备份一份原始固件（`esphome logs` + 官方 flash 备份工具）。

> ⚠️ **务必注意顺序**：EFR32 的 Boot 引脚（GPIO12）与 nRST（GPIO13）由 ESP32 控制。
> 若不慎让 EFR32 停在 Bootloader，Zigbee 芯片不会启动 —— 设备上电时配置会自动执行
> `on_boot`：关闭 download_mode、然后复位 Zigbee，正常情况下芯片会进入正常工作模式。

### 4.3 烧录 Zigbee 模块（EFR32MG21）的 EZSP 固件

ESPHome 固件只负责「做串口服务器」，**Zigbee 协议栈需要单独烧写**：

- 固件来源：
  <https://github.com/xsp1989/zigbeeFirmware/tree/master/firmware/ZigbeeBridge_SM-011-signed/EZSP>
- 选择 **EZSP** 目录下的 `.gbl` 固件（对应 SM-011 / EFR32MG21 协调器，ncp-uart-hw 类型，115200 波特率）
- 烧写方式二选一：
  1. **网关自带刷机工具**（部分版本 ZB-GW03 提供 Web 页面 / 专用工具，走网络刷 EFR32）
  2. **经 ESP32 透传刷写**：先用 HA / ESPHome 把 `Zigbee Download Mode` 开关打开（GPIO12 拉低），
     复位芯片后通过串口工具（如 `universal-silabs-flasher`）写入 `*.gbl`

刷完后关闭 `Download Mode` 并点击 **Zigbee Reset** 开关（或按板载复位按键）让新固件生效。

### 4.4 网络配置

默认使用 DHCP。可在 ESPHome 中追加静态 IP（示例，按需修改）：

```yaml
ethernet:
  type: LAN8720
  mdc_pin: 23
  mdio_pin: 18
  clk_mode: GPIO17_OUT
  phy_addr: 1
  power_pin: 16
  manual_ip:
    static_ip: 192.168.1.50
    gateway: 192.168.1.1
    subnet: 255.255.255.0
```

---

## 5. 接入 Zigbee2MQTT

在 `configuration.yaml`（新版为 `configuration.yaml` 中的 `serial` 段）里把适配器指向网关的 **TCP 串口**：

```yaml
serial:
  port: tcp://192.168.1.50:6638
  adapter: ezsp
  baudrate: 115200
```

要点：

- 端口必须是 `tcp://<网关IP>:6638`，**不要**填 `/dev/ttyUSB0`
- `adapter` 选 `ezsp`（EmberZNet）
- 首次接入会自动生成 `pan_id` / `network_key`，建议备份 `database.db`
- 若用旧版 Z2M，字段名为 `serial.port` + `serial.adapter`，写法一致

---

## 6. 接入 ZHA（Home Assistant）

ZHA 原生支持「串口服务器」形式（ezsp + TCP）：

1. 设置 → 设备与服务 → 添加集成 → **ZHA**
2. 手动输入设备路径：`socket://192.168.1.50:6638`
3. 波特率：`115200`，流控：**software**（与 mDNS TXT 中的 `data_flow_control=software` 一致）
4. 选择 **EZSP / EmberZNet** 无线电类型

> 若使用 `zha-quirks` 或需要更精确识别，可加上 mDNS 发现；
> 本固件已广播 `zb-gw03` 服务，ZHA 较新版本可直接自动发现。

---

## 7. ESPHome 实体说明

| 实体 | 类型 | 作用 |
| --- | --- | --- |
| `Zigbee Reset` | switch | 一键复位 EFR32（拉低 nRST 10 ms） |
| `Zigbee nRST` | switch（内部） | 底层复位引脚，一般不用手动操作 |
| `Zigbee Download Mode` | switch | 拉低 GPIO12，使 EFR32 进入 Bootloader，用于刷固件 |
| `Zigbee Reset Button` | binary_sensor | 板载按键，按下 = 退出下载模式 + 复位 |
| `Restart` | switch | 重启 ESP32 |
| `green led` | light | 绿色指示灯（可调亮度/闪烁） |
| `status_led` | 内部 | 系统状态指示（WiFi/网络异常时闪烁） |

---

## 8. 参数速查

| 项目 | 值 |
| --- | --- |
| ESP 主控 | ESP32（esp32dev） |
| Zigbee 芯片 | EFR32MG21（EZSP / ncp-uart-hw） |
| 串口参数 | 115200 / 8 / N / 1，无硬件流控 |
| Zigbee 串口 TCP 端口 | 6638 |
| ESPHome API 端口 | 6053 |
| OTA 端口 | 3232 |
| 主机名 | `zb-gw03.local` |
| 以太网 PHY | LAN8720，addr 1 |
| 固件框架 | Arduino，ESP-IDF 4.4.x（`espressif32@5.4.0` / `~3.20005.0`） |

---

## 9. 常见问题

**Q1：Z2M 报 `Failed to connect to tcp://...:6638`**
- 确认网关能 ping 通、端口开放：`nc -vz 192.168.1.50 6638`
- 确认 ESP32 已正常启动（日志中 `stream_server` 开始监听）
- 检查路由器是否隔离了客户端（AP isolation）

**Q2：能连上但 Zigbee 起不来（`EZSP 未响应`）**
- 多半是 EFR32 停在 Bootloader：关闭 `Download Mode` → 点击 `Zigbee Reset`
- 或 EFR32 没有烧 EZSP 固件 → 按 4.3 烧写

**Q3：串口数据有丢包 / 通信不稳**
- `stream_server` 的 `buffer_size` 默认 128，UART `rx_buffer_size` 为 256；
  可适当调大（如 256 / 512）后重新编译
- 避免与大量 OTA / 日志流量并发

**Q4：改了 hostname 后 `zb-gw03.local` 解析不到**
- 同步修改 `ethernet.use_address` 与 mDNS 服务名

**Q5：需要 WiFi 备份链路？**
- 本配置为纯以太网（LAN8720 占用 GPIO16/17/18/23）；
  若要用 WiFi，需删掉 `ethernet:` 段并添加 `wifi:`，否则 GPIO 冲突。

---

## 10. 目录结构

```
esphome-serial-server/
├── README.md          # 英文版（默认）
├── README.zh-CN.md    # 简体中文版（本文件）
├── README.txt         # 原始简要说明
└── zb-gw03.yaml       # ESPHome 配置（串口服务器模式）
```

---

## 11. 参考

- ESPHome 官方文档：<https://esphome.io/>
- `esphome-stream-server` 组件：<https://github.com/oxan/esphome-stream-server>
- EZSP 固件（ZigbeeBridge_SM-011-signed）：
  <https://github.com/xsp1989/zigbeeFirmware/tree/master/firmware/ZigbeeBridge_SM-011-signed/EZSP>
- Zigbee2MQTT：<https://www.zigbee2mqtt.io/>
- ZHA（Home Assistant）：<https://www.home-assistant.io/integrations/zha/>
- 上游项目参考：`syssi/esphome-zb-gw03`

---

## 12. 注意

- 配置文件中含 **OTA 密码** 与 **API 加密密钥**，公开仓库前请替换为自己的值。
- 设备表现为「网络串口」，请仅在内网使用，不要直接暴露 6638 端口到公网。
