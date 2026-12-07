# ZB-GW03 · ESPHome 串口服务器

**简体中文** | [English](README.md)

把 **ZB-GW03**（ESP32 + LAN8720 以太网 + 板载 EFR32MG21 Zigbee 芯片）刷成 ESPHome 固件，通过网络对外提供
板载 Zigbee 协调器。Zigbee 协议栈仍然运行在 EFR32MG21 上（EZSP / `ncp-uart-hw` 固件），ESP32 只负责
**以太网 → 串口** 的桥接以及复位 / 启动引脚控制。

三种访问方式：

- **UART 转 TCP 桥接**（端口 **6638**）—— Zigbee2MQTT 或 ZHA 通过原始 TCP 连接。
- **ESPHome serial proxy**（原生 API）—— 供 serialx / aioesphomeapi 客户端使用。
- **Web UI**（端口 **80**）—— 设备管理页面，以及 EFR32MG21 固件升级面板。

---

## 1. 工作原理

```
uart_tcp (TCP 6638) -----------+
                               |
serial_proxy (API 6053) -------+--> UART 115200 --> EFR32MG21 (EZSP)
                               |    + ezsp_proxy_tap
web_server (HTTP 80) ----------+
    + efr32_ota
```

- `uart_tcp`：ESPHome 内置组件的本地分支，新增 `acquire()` / `release()`，让 `efr32_ota` 在与 EFR32
  Bootloader 通信期间暂停双向转发。
- `serial_proxy`：上游 serial proxy 的本地分支（API 协议与组件名保持不变），支持独占交出 UART，并在 TX
  缓冲溢出时明确报错，而不是静默截断字节。
- `ezsp_proxy_tap`：在 serial proxy 客户端使用 PROTOCOL 模式时，代替 NCP 回复 EZSP/ASH 帧确认，避免
  网关到客户端链路较慢时 NCP 因超时自复位。
- `efr32_ota`：把上传的 EFR32 固件暂存到 ESP32 空闲的 app 分区，驱动 EFR32 进入 Gecko Bootloader，
  通过 XMODEM-CRC 传输镜像，并以合法的 ASH RSTACK 作为升级成功的判据。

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
| 以太网 REF_CLK | GPIO17 (OUT) | 50 MHz 时钟输出 |
| 以太网 PHY Power | GPIO16 | PHY 供电使能 |
| 状态 LED | GPIO15 | 反相，ESPHome `status_led` |
| 绿色指示灯 | GPIO14 (LEDC) | 可调亮度，反相 |
| I²C SDA / SCL | GPIO33 / GPIO32 | 50 kHz，已开启总线扫描 |

- 主控：**ESP32**（`esp32dev`，4 MB Flash，**ESP-IDF** 框架）
- 网口：**LAN8720**，`phy_addr: 1`
- 主机名：`zb-gw03.local`

---

## 3. 网络服务与端口

| 服务 | 端口 | 用途 |
| --- | --- | --- |
| `uart_tcp` server | **6638** | Zigbee 串口透传，供 Zigbee2MQTT / ZHA 连接 |
| Web UI | **80** | ESPHome 原生页面、Digest 认证、EFR32 升级面板 |
| ESPHome API | 6053 | 原生 API（已加密）；serial proxy 与 Home Assistant 集成 |
| ESPHome OTA | 3232 | ESP32 无线升级 |
| Web OTA | 80 | `http://<ip>/update`（web_server OTA） |

设备可通过 `zb-gw03.local` 访问。端口 6638 是普通 TCP 桥接，不会通过 mDNS 广播；请使用 IP 或主机名。

---

## 4. 快速开始

### 4.1 准备环境

- ESPHome **2026.11 或更高版本** —— 配置使用了 `clk:` 块和独立的 `safe_mode` 组件
  （CI 使用 2026.11.2）
- 首次烧录需要 USB-TTL 或板载 USB（视硬件版本），接线：3V3 / GND / TX / RX，并把 ESP32 拉进下载模式

### 4.2 编译并烧录 ESP32 固件

```bash
# 在本目录下执行
esphome run zb-gw03.yaml
```

也可以直接刷写 GitHub Release 中的预编译镜像：

```bash
esptool.py --chip esp32 --baud 460800 write_flash 0x0 'zb-gw03-<version>.factory.bin'
```

后续升级使用 `zb-gw03-<version>.ota.bin`，可通过 ESPHome Dashboard、`esphome upload` 或 Web UI 完成。

> EFR32 的 Boot 引脚（GPIO12）与 nRST（GPIO13）由 ESP32 控制。设备启动时 `on_boot` 会关闭
> `Download Mode` 并复位 Zigbee，正常情况下芯片会进入正常工作模式。

### 4.3 烧录 Zigbee 模块（EFR32MG21）的 EZSP 固件

ESPHome 固件只负责网络桥接，**Zigbee 协议栈需要单独烧写**：

- 固件来源：
  <https://github.com/xsp1989/zigbeeFirmware/tree/master/firmware/ZigbeeBridge_SM-011-signed/EZSP>
- 选择 **EZSP** 目录下的 `.gbl` 固件（对应 SM-011 / EFR32MG21 协调器，`ncp-uart-hw`，115200 波特率）

**方式 A —— Web UI（推荐）：**

1. 打开 `http://zb-gw03.local/` 并登录（账号密码在 `web_server.auth` 中配置）。
2. 在 **EFR32MG21 固件升级** 区域选择 `.gbl` / `.ebl` / `.ota` / `.bin` 文件并开始升级。
3. 组件会自动从 `uart_tcp` 和 `serial_proxy` 手中接管串口，驱动 EFR32 进入 Bootloader、写入镜像并验证。
   升级期间 Zigbee 会中断约 1–2 分钟，请不要断电。

**方式 B —— 手动透传：**

1. 打开 `Zigbee Download Mode`（GPIO12 拉低），然后复位 EFR32。
2. 使用 `universal-silabs-flasher` 等工具写入 `.gbl`。
3. 关闭 `Download Mode` 并点击 `Zigbee Reset`（或按板载复位按键）。

升级面板使用以下接口（与 Web UI 使用同一套认证）：

```bash
curl --digest -u 'admin:<password>' -F "file=@ncp-uart-hw.gbl" http://zb-gw03.local/api/efr32/ota
curl --digest -u 'admin:<password>' http://zb-gw03.local/api/efr32/ota/status
curl --digest -u 'admin:<password>' http://zb-gw03.local/api/efr32/info
```

### 4.4 网络配置

默认使用 DHCP。如需固定 IP，可扩展 `ethernet` 段：

```yaml
ethernet:
  type: LAN8720
  mdc_pin: 23
  mdio_pin: 18
  clk:
    mode: CLK_OUT
    pin: GPIO17
  phy_addr: 1
  power_pin: 16
  manual_ip:
    static_ip: 192.168.1.50
    gateway: 192.168.1.1
    subnet: 255.255.255.0
```

---

## 5. 接入 Zigbee2MQTT

把适配器指向网关的 **TCP 串口**：

```yaml
serial:
  port: tcp://192.168.1.50:6638
  adapter: ember
  baudrate: 115200
  rtscts: false
```

要点：

- 端口必须是 `tcp://<网关IP>:6638`，**不要**填 `/dev/ttyUSB0`
- `adapter` 使用 `ember`（EmberZNet；旧版 z2m 使用 `ezsp`）
- 首次接入会自动生成 `pan_id` / `network_key`，建议备份 `database.db`
- Zigbee2MQTT **不支持** ESPHome serial proxy，请始终使用 TCP 桥接
- 请使用有线以太网，不要把协调器链路跑在 Wi-Fi 上

---

## 6. 接入 ZHA（Home Assistant）

ZHA 原生支持串口服务器（EZSP over TCP）：

1. 设置 → 设备与服务 → 添加集成 → **ZHA**
2. 手动输入设备路径：`socket://192.168.1.50:6638`
3. 波特率：`115200`，不使用硬件流控
4. 选择 **EZSP / EmberZNet** 无线电类型

> 仅在需要自定义设备支持时才需要 `zha-quirks`。

---

## 7. ESPHome serial proxy（serialx）

`serial_proxy` 通过 ESPHome 原生 API（端口 6053，已启用加密）提供同一根 UART。客户端必须支持 ESPHome
serial proxy 协议，例如 `serialx` 或 `aioesphomeapi`；它不是普通 TCP socket，因此 Zigbee2MQTT 无法使用。

- 实例名：`ZB-GW03 Zigbee EZSP`，端口类型 `TTL`。
- 将端口切换到 **PROTOCOL** 模式可启用 `ezsp_proxy_tap`；tap 会代回 ASH 帧确认，避免 NCP 等待慢客户端时超时。
- 如果 `efr32_ota` 升级期间有客户端在线，代理会保留订阅但暂停流量，直到升级释放串口。

---

## 8. Web UI 与 EFR32 升级

`web_server` v3 在 80 端口提供原生页面。`js_include: addons.js` 会在页面中加入 **EFR32MG21 固件升级** 卡片
（该文件被编译进固件，通过 `/0.js` 提供）。

接口（与 Web UI 使用同一套认证）：

| 方法 | 路径 | 用途 |
| --- | --- | --- |
| GET | `/api/efr32/info` | 模块信息 |
| GET | `/api/efr32/ota/status` | 升级状态与进度（JSON） |
| POST | `/api/efr32/ota` | `multipart/form-data` 上传，字段名 `file` |

上传的镜像会暂存到 ESP32 空闲的 app 分区（本配置最大 1536 kB）。随后 EFR32 被复位并进入 Gecko Bootloader，
通过 XMODEM-CRC 写入，并以 NCP 返回的合法 ASH RSTACK 作为成功判据；仅仅“传完”不会被视为成功。

---

## 9. ESPHome 实体说明

| 实体 | 类型 | 作用 |
| --- | --- | --- |
| `Zigbee Reset` | switch | 拉低 nRST 10 ms，复位 EFR32 |
| `Zigbee nRST` | switch（内部） | 底层复位引脚，一般不用手动操作 |
| `Zigbee Download Mode` | switch | 拉低 GPIO12，使 EFR32 进入 Bootloader |
| `Zigbee Reset Button` | binary_sensor | 板载按键，按下 = 退出下载模式 + 复位 |
| `Restart` | switch | 重启 ESP32 |
| `Green LED` | light | 绿色指示灯（可调亮度/闪烁） |
| `status_led` | 内部 | 系统状态指示（网络异常时闪烁） |

---

## 10. 参数速查

| 项目 | 值 |
| --- | --- |
| ESP 主控 | ESP32（`esp32dev`，4 MB Flash） |
| 固件框架 | ESP-IDF（ESPHome 2026.11 或更高） |
| Zigbee 芯片 | EFR32MG21（EZSP / `ncp-uart-hw`） |
| 串口参数 | 115200 / 8 / N / 1，无硬件流控 |
| Zigbee 串口 TCP 端口 | 6638（`uart_tcp`） |
| Web UI | 80（Digest 认证） |
| ESPHome API 端口 | 6053（已加密） |
| ESPHome OTA 端口 | 3232（另有 web_server OTA） |
| 主机名 | `zb-gw03.local` |
| 以太网 PHY | LAN8720，addr 1，GPIO17 CLK_OUT |

---

## 11. 常见问题

**Q1：Z2M 报 `Failed to connect to tcp://...:6638`**
- 确认网关能 ping 通、端口开放：`nc -vz 192.168.1.50 6638`
- 确认 ESP32 已正常启动（日志中 `uart_tcp` 开始监听）
- 检查路由器是否隔离了客户端（AP isolation）

**Q2：网关能连上，但 Z2M 仍报串口错误**
- Zigbee2MQTT 无法使用 ESPHome serial proxy，请改用 `tcp://<ip>:6638` 并设置 `adapter: ember`
- 不要配置 `/dev/ttyUSB0` 等本地串口

**Q3：能连上但 Zigbee 起不来（`EZSP 未响应`）**
- 多半是 EFR32 停在 Bootloader：关闭 `Download Mode` → 点击 `Zigbee Reset`
- 或 EFR32 没有烧 EZSP 固件 → 按 4.3 烧写

**Q4：日志出现 `TX buffer full ... dropped N bytes`**
- 这是 serial proxy 分支在明确报告缓冲溢出，而不是静默截断
- 调大 `uart.tx_buffer_size`（当前 512），或降低客户端写入突发量

**Q5：EFR32 升级上传被拒绝**
- 检查扩展名（`.gbl` / `.ebl` / `.ota` / `.bin`）、Web UI 登录状态，以及镜像是否超过 `max_upload_size`
  （当前 1536 kB）
- 通过 `/api/efr32/ota/status` 查看失败原因

**Q6：`zb-gw03.local` 解析不到**
- 直接使用 IP 地址，并检查 `ethernet.use_address` / `domain`
- 部分路由器会阻止跨 VLAN 或访客网络的 mDNS

**Q7：需要 WiFi 备份链路？**
- 本配置为纯以太网（LAN8720 占用 GPIO16/17/18/23）；若要用 WiFi，需删掉 `ethernet:` 段并添加 `wifi:`，
  否则 GPIO 冲突。

**Q8：编译提示缺少 `addons.js`**
- `web_server.js_include` 要求该文件与 `zb-gw03.yaml` 位于同一目录；请把它提交到仓库

**Q9：CI 没有发布 Release**
- 版本号来自 `esphome.project.version`，请先在 `zb-gw03.yaml` 中提升版本
- 已存在的 `esphome-v<version>` Release 会被跳过；可在手动运行工作流时勾选 `force` 覆盖

---

## 12. 目录结构

```
esphome-serial-server/
├── README.md          # 英文版（默认）
├── README.zh-CN.md    # 简体中文版（本文件）
├── README.txt         # 原始简要说明
├── addons.js          # Web UI 的 EFR32MG21 升级面板
├── zb-gw03.yaml       # ESPHome 配置
└── components/
    ├── efr32_ota/     # 通过 Web Server 升级 EFR32 固件
    ├── ezsp_proxy_tap/ # ASH 代确认
    ├── serial_proxy/  # 自维护串口代理（独占访问）
    └── uart_tcp/      # 带 acquire()/release() 的 uart_tcp 分支
```

---

## 13. 自动构建与发布

`.github/workflows/esphome-serial-server.yml` 负责构建本项目并发布 GitHub Release：

- **触发**：push 到 `main` 且改动涉及 `esphome/esphome-serial-server/**`（或工作流文件），以及手动
  `workflow_dispatch`。
- **版本**：读取 `esphome.project.version`，生成 tag `esphome-v<version>`。
- **工具链**：默认 ESPHome `2026.11.2`，手动运行时可以指定其他版本。
- **产物**：`zb-gw03-<version>.factory.bin`、`.ota.bin`、`.bin`、配置文件以及 `SHA256SUMS.txt`。
- **同版本 Release 已存在时自动跳过**，除非手动运行并勾选 `force`。

发版只需提升版本号并推送：

```yaml
esphome:
  project:
    version: 2.1.1
```

---

## 14. 参考

- ESPHome 官方文档：<https://esphome.io/>
- ESPHome serial proxy（上游）：<https://esphome.io/components/serial_proxy.html>
- EZSP 固件（ZigbeeBridge_SM-011-signed）：
  <https://github.com/xsp1989/zigbeeFirmware/tree/master/firmware/ZigbeeBridge_SM-011-signed/EZSP>
- Zigbee2MQTT：<https://www.zigbee2mqtt.io/>
- ZHA（Home Assistant）：<https://www.home-assistant.io/integrations/zha/>
- 上游项目参考：`syssi/esphome-zb-gw03`

---

## 15. 注意

- 配置文件中含 **Web UI 密码**、**OTA 密码** 与 **API 加密密钥**，公开仓库前请全部替换为自己的值。
- 设备表现为「网络串口」，请仅在内网使用，不要直接暴露 6638 端口到公网。
- ESP32 固件不包含 Zigbee 协议栈，EFR32MG21 需要单独烧写。
