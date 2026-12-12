# ZB-GW03 · ESPHome OpenThread 边界路由器（OTBR）

**简体中文** | [English](README.md)

把 **ZB-GW03**（ESP32 + LAN8720 以太网 + 板载 EFR32MG21）刷成一台独立的
**OpenThread 边界路由器**：ESP32 跑 Thread 协议栈并承担 Border Router 角色，
EFR32MG21 跑 **RCP**（Radio Co-Processor）固件，只负责 802.15.4 射频。

> ⚠️ **实验性功能。** 本配置目前并不稳定，可能存在各种问题、功能缺失，且会随 ESPHome 版本变化。
> 不要用在生产环境或「不能出故障」的场景。

> ❗ **关键限制：** ESPHome 尚未实现 **OTBR REST API**，因此本设备**无法**接入
> Home Assistant 的 *OpenThread Border Router* 集成 / 附加组件。
> 它可以自己组建并运行一套 Thread 网络，但 HA 无法通过 OTBR 面板管理它。

---

## 1. 这个模式做了什么

```
        ┌──────────────────────────── ESP32 (ESPHome) ────────────────────────────┐
        │  OpenThread FTD  +  Border Router 角色                                   │
        │  ┌──────────────┐   UART 230400 (Spinel)   ┌──────────────────────────┐ │
        │  │ Thread 协议栈 │ ◄──────────────────────► │  RCP 驱动                │ │
        │  └──────┬───────┘   RX=GPIO4 TX=GPIO2      └────────────┬─────────────┘ │
        │         │                                                │ nRST=GPIO13   │
        └─────────┼────────────────────────────────────────────────┼───────────────┘
                  │ IPv6 骨干网（以太网 / LAN8720）                 │
        ┌─────────▼─────────┐                          ┌───────────▼──────────────┐
        │  局域网 / IPv6     │                          │  EFR32MG21 + ot-rcp 固件 │
        │  (路由器、主机)     │                          │  仅作 802.15.4 射频       │
        └───────────────────┘                          └───────────┬──────────────┘
                                                                   │ 802.15.4
                                                       ┌───────────▼──────────────┐
                                                       │  Thread 网状网络（节点）  │
                                                       └──────────────────────────┘
```

- **ESP32**：以 **FTD**（Full Thread Device）身份运行 OpenThread 协议栈并承担边界路由器角色，
  通过**以太网上的 IPv6** 把 Thread 网络桥接到局域网。
- **EFR32MG21**：跑 `ot-rcp` 固件，纯粹作为射频前端，通过 UART 以 Spinel 协议在 **230400** 波特率下被驱动。
- **骨干网接口**：`ethernet`（LAN8720）。文件里有 WiFi 段但默认被注释掉。

---

## 2. OTBR 模式 vs. Zigbee 串口服务器模式

同一块硬件支持两种完全不同的固件，二选一：

| | **OTBR（本目录）** | **Zigbee 串口服务器**（`../esphome-serial-server`） |
| --- | --- | --- |
| 协议 | Thread / OpenThread | Zigbee（EmberZNet） |
| ESP32 角色 | 自己跑 Thread 协议栈 | 纯 TCP↔UART 桥接 |
| EFR32 固件 | **`ot-rcp`**（RCP） | **EZSP**（`ncp-uart-hw`） |
| 串口波特率 | **230400** | 115200 |
| 上位机软件 | 不需要（自包含） | Zigbee2MQTT / ZHA |
| HA 集成 | ❌ 不可能（无 REST API） | ✅ 经 Z2M / ZHA |
| EFR32 升级 | 不支持 —— 需先刷串口服务器固件再升级 | Web UI 卡片或 telnet 6638 |
| 稳定性 | 实验性 | 稳定、广泛使用 |

> 两种固件需要**不同的 EFR32 镜像**。切换模式意味着两颗芯片都要重刷。

---

## 3. 硬件与引脚映射

| 功能 | ESP32 GPIO | 说明 |
| --- | --- | --- |
| RCP UART RX | GPIO4 | 接 EFR32 的 TX，**230400** 8N1 |
| RCP UART TX | GPIO2 | 接 EFR32 的 RX |
| RCP 复位 | GPIO13 | 由 `openthread` 组件自动控制 |
| EFR32 Boot / Download Mode | GPIO12 | 拉低进入 Bootloader（刷 RCP 固件） |
| Zigbee Reset 按键 | GPIO34 | 按下 → 强制关闭 `download_mode` |
| 以太网 MDC | GPIO23 | LAN8720 |
| 以太网 MDIO | GPIO18 | LAN8720 |
| 以太网 REF_CLK | GPIO17 | `CLK_OUT` 模式 |
| 以太网 PHY Power | GPIO16 | PHY 供电使能 |
| 状态 LED | GPIO15 | 反相，`status_led` |
| 绿色指示灯 | GPIO14 (LEDC) | 可调亮度，反相 |
| I²C SDA / SCL | GPIO33 / GPIO32 | 已声明总线，50 kHz，开启扫描 |

- 主控：**ESP32**（`esp32dev`，4 MB Flash，**ESP-IDF** 框架）
- 网口：**LAN8720**，`phy_addr: 1`
- 主机名：`zb-gw03.local`，通过 `network:` 段显式开启 IPv6

---

## 4. OpenThread 配置说明

```yaml
openthread:
  device_type: FTD
  channel: 26
  network_name: OpenThread-8f28
  pan_id: 0x8f28
  ext_pan_id: 0xd63e8e3e495ebbc3
  pskc: 0xc23a76e98f1a6483639b1ac1271e2e27
  mesh_local_prefix: fd53:145f:ed22:ad81::/64
  force_dataset: true

  border_router:
    backbone: ethernet
    rcp:
      rx_pin: GPIO4
      tx_pin: GPIO2
      reset_pin: GPIO13
      baud_rate: 230400

  core_options:
    OPENTHREAD_CONFIG_COAP_BLOCKWISE_TRANSFER_ENABLE: "1"
    OPENTHREAD_CONFIG_MAC_DEFAULT_MAX_FRAME_RETRIES_DIRECT: "5"

  network_key: "0123456789abcdef0123456789abcdef"
```

| 参数 | 当前值 | 含义 |
| --- | --- | --- |
| `device_type` | `FTD` | 完整 Thread 设备 —— 边界路由器必须是 FTD |
| `channel` | `26` | 802.15.4 信道（11–26）。26 在多数 WiFi 干扰之上 |
| `network_name` | `OpenThread-8f28` | Thread 网络名称 |
| `pan_id` | `0x8f28` | 802.15.4 PAN ID |
| `ext_pan_id` | `0xd63e8e3e495ebbc3` | 扩展 PAN ID（8 字节） |
| `pskc` | `0xc23a...2e27` | Commissioner 预共享密钥（16 字节） |
| `mesh_local_prefix` | `fd53:145f:ed22:ad81::/64` | on-mesh 地址的 ULA 前缀 |
| `network_key` | `0123...cdef`（演示） | Thread 主密钥（16 字节 / 32 位十六进制） |
| `force_dataset` | `true` | 每次启动都用 YAML 里的数据集覆盖已存的 |
| `backbone` | `ethernet` | Thread↔LAN 桥接走有线接口 |

> 🔐 **这些值只是仓库里的示例。** 使用前请修改 `network_name`、`pan_id`、`ext_pan_id`、`pskc`、
> `mesh_local_prefix`，尤其是 `network_key` —— 知道这些值的人都能加入你的 Thread 网络。

`force_dataset: true` 表示启动时 YAML 中的数据集总是优先。调试阶段很方便，
但它也会**覆盖你后续（例如通过 Commissioner）配好的数据集**。参数定稿后建议改成 `false`。

`core_options` 会编译进 ESP-IDF 的 OpenThread 构建：
`COAP_BLOCKWISE_TRANSFER_ENABLE` 打开分块 CoAP 传输（部分入网 / Thread 内 OTA 流程需要），
MAC 重传选项把直连帧重传次数从默认值提高到 5，链路更抗丢包。

---

## 5. 编译与烧录

### 5.1 演示密钥与 OTA 密码

为了让固件开箱即用，YAML 在两处嵌入了同一个 32 位十六进制（16 字节）值：

```yaml
ota:
  - platform: esphome
    password: "0xdfd34f0f05cad978ec4e32b0413038ff"

openthread:
  network_key: "0xdfd34f0f05cad978ec4e32b0413038ff"
```

- **Thread 网络密钥**（`openthread.network_key`）—— 所有要加入该 Thread 网络的节点必须使用同一个值。
- **ESPHome OTA 密码**（`ota.password`）—— 通过 `esphome upload`、ESPHome Dashboard 或 OTA 工具升级
  ESP32 时需要提供。

该值已提交到仓库，请视为公开值，仅用于演示和首次测试。部署到自己的网络前建议：

1. 将两处都替换为新的 32 位十六进制值；OTA 密码也可以使用其他字符串，两者不必相同。
2. 重新编译并烧录。修改 `network_key` 会生成不同的 Thread 网络，已有节点需要重新入网。
3. OTA 升级时使用新密码：Dashboard 会提示输入，CLI 可用
   `esphome upload esphome_otbr.yaml --device DEVICE_IP --ota-password '<password>'`。

如果不希望把密钥提交到 Git，可以把字面值改回 `!secret ...`，并在 YAML 同目录创建包含同一密钥的
`secrets.yaml`。

### 5.2 ESP32 固件

`backbone: ethernet` 需要 ESPHome **2026.12 或更高版本**。在 2026.12.0 正式版发布前，请安装 beta：

```bash
python -m pip install --upgrade "esphome==2026.12.0b1"
esphome version
```

然后运行：

```bash
# 在本目录下执行
esphome run esphome_otbr.yaml
```

- 框架是 **ESP-IDF**（`version: recommended`），首次编译明显比 Arduino 构建更慢。
- `ota: allow_partition_access: true` 已开启 —— 本构建需要 OTA 能访问分区表。
  OTA 端口为 **3232**。

### 5.3 EFR32MG21 的 RCP 固件

Thread 协议栈需要射频芯片上配套的 **RCP** 固件：

- 固件来源：
  <https://github.com/xsp1989/zigbeeFirmware/tree/master/firmware/ZigbeeBridge_SM-011-signed/ot-rcp>
- 选择 **`ot-rcp`** 目录下的镜像（SM-011 / EFR32MG21，UART 上的 Spinel，**230400** 波特率）。
  这与串口服务器模式用的 EZSP 固件**不是同一个镜像**。
- 烧写方式三选一：
  1. **网关自带刷机工具** —— 部分 ZB-GW03 版本提供 Web 页面或工具，走网络刷 EFR32。
  2. **经 ESP32 透传刷写** —— 打开 `Zigbee Download Mode`（GPIO12 拉低），复位芯片后
     用 `universal-silabs-flasher` 等串口工具写入镜像。
  3. **直接接 SWD / UART 到 EFR32** —— 有物理访问条件且有合适调试器时。

刷完后关闭 `Download Mode`。设备启动时配置会自动清除 `download_mode`
（`on_boot` 优先级 600），而 `reset_pin`（GPIO13）由 `openthread` 组件自己驱动。

> ⚠️ 如果 RCP 固件缺失、镜像不匹配或波特率不一致，ESP32 日志会报 Spinel / `rcp` 错误，
> Thread 接口永远起不来。

### 5.4 网络配置

默认使用 DHCP。需要固定 IP 时加 `manual_ip`：

```yaml
ethernet:
  type: LAN8720
  mdc_pin: 23
  mdio_pin: 18
  phy_addr: 1
  power_pin: 16
  clk:
    pin: GPIO17
    mode: CLK_OUT
  manual_ip:
    static_ip: 192.168.1.50
    gateway: 192.168.1.1
    subnet: 255.255.255.0
```

> 注意语法与 Zigbee 配置不同：本文件用嵌套的 `clk: { pin: GPIO17, mode: CLK_OUT }`，
> 而不是 `clk_mode: GPIO17_OUT`。请保留与你 ESPHome 版本匹配的写法。

IPv6 必须保持开启（`network: enable_ipv6: true`）—— Thread 的 on-mesh 前缀通过 IPv6 通告，
关掉 IPv6 边界路由器就没有意义了。

---

## 6. 验证 Thread 网络

1. **启动日志** —— `logger: level: VERY_VERBOSE` 会打印 OpenThread 状态。
   观察角色是否变为 `leader`，以及 border router 服务是否启动。
2. **接口状态** —— 日志中 Thread 接口应显示 `leader`
   （若已有别的边界路由器主导该分区，则显示 `router`）。
3. **ping 通 on-mesh 前缀** —— 在支持 IPv6 的局域网主机上：
   ```bash
   ping6 fd53:145f:ed22:ad81::1     # 按你的 mesh_local_prefix 调整
   ```
4. **让节点入网** —— 用同一套数据集（网络名、信道、PAN ID、network key、PSKc）给 Thread 设备配网。
   入网后它会拿到 `mesh_local_prefix` 下的地址，从而可从局域网访问。

`logger` 默认是 `VERY_VERBOSE` + `baud_rate: 921600`，调试时很好用，长期运行则过于啰嗦。
跑通之后建议降到 `INFO`。

---

## 7. 限制说明

- ❌ **没有 OTBR REST API。** ESPHome 的 `openthread` 组件没有暴露 Home Assistant
  *OpenThread Border Router* 集成所依赖的 REST 接口（`/node`、`/dataset`、`/commissioner` 等）。
  因此本设备**不能作为 OTBR 接入 HA**。这是框架能力缺失，不是配置写错了。
- ❌ 没有 Thread 配网界面。节点入网需要你手动使用数据集参数。
- ⚠️ **实验性** —— 配置与底层 ESPHome 组件都还在演进。
- ⚠️ 单射频、不能 Zigbee 与 Thread 并行：EFR32MG21 同一时间只服务一种协议，
  两种模式需要不同固件镜像。
- ⚠️ 本配置没有 Zigbee 复位开关 —— 复位由 `openthread` 组件接管。

---

## 8. ESPHome 实体

| 实体 | 类型 | 作用 |
| --- | --- | --- |
| `Restart` | switch | 重启 ESP32 |
| `Zigbee Download Mode` | switch | 拉低 GPIO12，使 EFR32 进入 Bootloader（刷 RCP 固件） |
| `Zigbee Reset Button` | binary_sensor | 板载按键，按下 = 清除下载模式 |
| `green led` | light | 绿色指示灯（可调亮度/闪烁） |
| `status_led` | 内部 | 系统状态指示 |

API：端口 **6053**，已启用加密。OTA：端口 **3232**，密码为 YAML 中嵌入的演示密钥
（见 5.1 节）。

---

## 9. 常见问题

**Q1：Thread 起不来 / 日志报 `rcp` 或 Spinel 错误**
- RCP 固件缺失或镜像不对 → 要刷 `ot-rcp`，不是 EZSP 镜像
- 波特率不匹配：`rcp.baud_rate` 必须是 **230400**
- EFR32 卡在 Bootloader → 确认 `Zigbee Download Mode` 已关闭，然后断电重启

**Q2：设备起来了但没有 IPv6 / 局域网访问不到 Thread 节点**
- 必须有 `network: enable_ipv6: true`
- 路由器 / 交换机需要放行 IPv6；部分 AP 会拦组播（Thread 的 MLE / CoAP 依赖组播）
- 核对 YAML 里的 mesh-local 前缀与你 ping 的是否一致

**Q3：节点能入网但拿不到可路由地址**
- `force_dataset: true` 会覆盖后续设置的数据集 —— 配网完成后改成 `false`
- 确认节点使用了完全相同的 network key、PSKc、PAN ID 与信道

**Q4：首次编译失败或超时**
- ESP-IDF 构建很重，给编译机器足够的时间和磁盘空间
- 先 `esphome clean esphome_otbr.yaml` 再重试

**Q5：能用 WiFi 代替以太网吗？**
- 取消 `wifi:` 段注释并删除 `ethernet:`（LAN8720 占用 GPIO16/17/18/23）。
  保留 `network: enable_ipv6: true`。但边界路由器强烈建议用有线。

**Q6：为什么 HA 认不出它是边界路由器？**
- 这是预期行为，见第 7 节。ESPHome 的 OpenThread 支持里没有 REST API。

---

## 10. 自动构建与发布

`.github/workflows/esphome-otbr.yml` 负责构建本项目并发布 GitHub Release：

- **触发**：push 到 `main` 且改动涉及 `esphome/esphome-otbr/**`（或工作流文件），以及手动
  `workflow_dispatch`。
- **版本**：读取 `esphome.project.version`，生成 tag `esphome-otbr-v<version>`。
- **工具链**：默认 ESPHome `2026.12.0b1`（`backbone: ethernet` 需要 2026.12+，正式版发布后改为
  `2026.12.0`）；手动运行时可以指定其他版本。
- **凭据**：演示用的 Thread 网络密钥与 OTA 密码直接嵌入在 YAML 中，构建不需要任何仓库 Secret。
  部署到自己的网络前请替换。
- **产物**：`zb-gw03-otbr-<version>.factory.bin`、`.ota.bin`、`.bin`、配置文件以及 `SHA256SUMS.txt`。
- **同版本 Release 已存在时自动跳过**，除非手动运行并勾选 `force`。

发版只需提升版本号并推送：

```yaml
esphome:
  project:
    version: 2.0.2
```

---

## 11. 目录结构

```
esphome-otbr/
├── README.md            # 英文版（默认）
├── README.zh-CN.md      # 简体中文版（本文件）
├── README.txt           # 原始简要说明
└── esphome_otbr.yaml    # ESPHome 配置（OTBR 模式）
```

---

## 12. 参考

- ESPHome OpenThread 组件：<https://esphome.io/components/openthread.html>
- OpenThread 边界路由器文档：<https://openthread.io/guides/border-router>
- RCP 固件（ZigbeeBridge_SM-011-signed / ot-rcp）：
  <https://github.com/xsp1989/zigbeeFirmware/tree/master/firmware/ZigbeeBridge_SM-011-signed/ot-rcp>
- `esphome-stream-server` 组件（本配置声明但未使用）：
  <https://github.com/oxan/esphome-stream-server>
- 上游项目参考：`syssi/esphome-zb-gw03`

---

## 13. 注意

- YAML 里硬编码了 **API 加密密钥**、**OTA 密码** 与 **Thread 网络密钥**。
  OTA 密码与 Thread 密钥都使用公开的演示值 `0123456789abcdef0123456789abcdef`。
  部署到自己的网络前请全部替换；修改 Thread 密钥会生成新的 Thread 网络。
- Thread 数据集参数（`pskc`、`ext_pan_id`、`mesh_local_prefix`、`pan_id`）是示例值，
  应视为已泄露，请重新生成。
- ESP32 是边界路由器：只放在可信局域网内，不要把 API / OTA 端口暴露到公网。
