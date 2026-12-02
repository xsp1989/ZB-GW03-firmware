# ZB-GW03 · ESPHome UART Serial Server

**English** | [简体中文](README.zh-CN.md)

Turn the **ZB-GW03** (ESP32 + LAN8720 Ethernet + on-board EFR32MG21 Zigbee module) into an ESPHome device that
exposes the on-board Zigbee radio as a **UART-over-TCP serial server**, so **Zigbee2MQTT (Z2M)** or **ZHA** can connect
to the coordinator over the network — no USB serial adapter, no need to keep the gateway next to the host.

> This repo implements the *network serial* approach: the Zigbee stack still runs on the EFR32MG21 (EZSP firmware).
> The ESP32 only bridges **Ethernet → UART** and controls reset / boot pins.

---

## 1. How it works

```
┌──────────────┐   TCP :6638    ┌───────────────────────┐   UART 115200   ┌──────────────────┐
│  Z2M / ZHA   │ ─────────────► │  ZB-GW03 (ESP32)      │ ──────────────► │  EFR32MG21       │
│  (host)      │ ◄───────────── │  ESPHome stream_server│ ◄────────────── │  EZSP firmware   │
└──────────────┘                │  + LAN8720 Ethernet   │                 │  Zigbee coord.   │
                                └───────────────────────┘                 └──────────────────┘
```

- **ESP32 side**: ESPHome plus the external `stream_server` component, which bridges the internal UART to a TCP
  socket on port **6638**.
- **Radio side**: the EFR32MG21 runs EmberZNet (EZSP) firmware and acts as the Zigbee coordinator.
- **Power & network**: a single Ethernet cable is enough (PoE-capable variants are powered from the port).

---

## 2. Hardware & pin mapping

| Function | ESP32 GPIO | Notes |
| --- | --- | --- |
| Zigbee UART RX | GPIO4 | Connected to EFR32 TX, 115200 8N1 |
| Zigbee UART TX | GPIO2 | Connected to EFR32 RX |
| Zigbee nRST | GPIO13 | Active low, resets the EFR32 |
| Zigbee Boot / Download Mode | GPIO12 | Pull low to enter the EFR32 bootloader (firmware flashing) |
| Zigbee Reset Button | GPIO34 | On press → leave download mode and reset the radio |
| Ethernet MDC | GPIO23 | LAN8720 |
| Ethernet MDIO | GPIO18 | LAN8720 |
| Ethernet REF_CLK | GPIO17 (OUT) | Clock output mode |
| Ethernet PHY Power | GPIO16 | PHY power enable |
| Status LED | GPIO15 | Inverted, ESPHome `status_led` |
| Green indicator | GPIO14 (LEDC) | Dimmable, inverted |

- MCU: **ESP32** (`esp32dev`, 4 MB flash, Arduino framework)
- PHY: **LAN8720**, `phy_addr: 1`
- Hostname: `zb-gw03.local`

---

## 3. Network services & ports

| Service | Port | Purpose |
| --- | --- | --- |
| `stream_server` | **6638** | Zigbee serial passthrough (Z2M / ZHA connect here) |
| ESPHome API | 6053 | Native Home Assistant integration (encryption enabled) |
| OTA | 3232 | Wireless firmware updates |
| mDNS | — | Advertises `_tcp` service `zb-gw03` with `radio_type=ezsp`, `baud_rate=115200` |

mDNS TXT record:

```
service: _tcp  port: 6638
name=zb-gw03  version=1.0  radio_type=ezsp  baud_rate=115200  data_flow_control=software
```

---

## 4. Quick start

### 4.1 Prerequisites

- ESPHome **≥ 2023.12.5** (declared via `min_version` in the config)
- For the first flash you need a USB-TTL adapter or the on-board USB port (depends on hardware revision).
  Wire 3V3 / GND / TX / RX and put the ESP32 into download mode.

### 4.2 Build & flash the ESP32 firmware

```bash
# run from this directory
esphome run zb-gw03.yaml
```

For the first time, consider `esphome compile zb-gw03.yaml` and keep a backup of the stock firmware
(`esphome logs` plus your preferred flash dump tool).

> ⚠️ **Order matters**: the EFR32 boot pin (GPIO12) and nRST (GPIO13) are driven by the ESP32.
> If the EFR32 is left in the bootloader, the radio will not start. On every boot the config runs its
> `on_boot` actions: turn off `download_mode`, then pulse the Zigbee reset — under normal conditions the
> chip comes up in normal operating mode.

### 4.3 Flash the Zigbee module (EFR32MG21) with EZSP firmware

The ESPHome firmware only provides the serial server; **the Zigbee stack must be flashed separately**:

- Firmware source:
  <https://github.com/xsp1989/zigbeeFirmware/tree/master/firmware/ZigbeeBridge_SM-011-signed/EZSP>
- Pick the `.gbl` image inside the **EZSP** folder (SM-011 / EFR32MG21 coordinator, `ncp-uart-hw`, 115200 baud)
- Two flashing options:
  1. **Vendor flashing tool** — some ZB-GW03 revisions ship a web UI or dedicated utility that flashes the EFR32 over the network.
  2. **Through the ESP32 passthrough** — turn on `Zigbee Download Mode` in HA / ESPHome (GPIO12 low),
     reset the chip, then flash the `*.gbl` with a serial tool such as `universal-silabs-flasher`.

When done, turn `Download Mode` off and press the **Zigbee Reset** switch (or the on-board reset button)
so the new firmware takes effect.

### 4.4 Network configuration

DHCP is used by default. To pin a static address, extend the `ethernet` block:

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

## 5. Connecting Zigbee2MQTT

Point the adapter at the gateway's **TCP serial** endpoint:

```yaml
serial:
  port: tcp://192.168.1.50:6638
  adapter: ezsp
  baudrate: 115200
```

Key points:

- The port must be `tcp://<gateway-ip>:6638` — **do not** use `/dev/ttyUSB0`
- `adapter` must be `ezsp` (EmberZNet)
- `pan_id` / `network_key` are generated on first pairing; back up `database.db`
- Older Z2M releases used `serial.port` + `serial.adapter` — same syntax

---

## 6. Connecting ZHA (Home Assistant)

ZHA natively supports serial servers (ezsp over TCP):

1. Settings → Devices & Services → Add Integration → **ZHA**
2. Enter the device path manually: `socket://192.168.1.50:6638`
3. Baud rate `115200`, flow control **software** (matches `data_flow_control=software` in the mDNS TXT record)
4. Choose the **EZSP / EmberZNet** radio type

> Recent ZHA versions can auto-discover this gateway because the firmware advertises the `zb-gw03` mDNS service.
> Add `zha-quirks` handling only if you need custom device support.

---

## 7. ESPHome entities

| Entity | Type | Purpose |
| --- | --- | --- |
| `Zigbee Reset` | switch | One-shot EFR32 reset (pulses nRST low for 10 ms) |
| `Zigbee nRST` | switch (internal) | Raw reset line; normally not used directly |
| `Zigbee Download Mode` | switch | Pulls GPIO12 low to put the EFR32 into its bootloader for flashing |
| `Zigbee Reset Button` | binary_sensor | On-board button: leaves download mode and resets the radio |
| `Restart` | switch | Reboot the ESP32 |
| `green led` | light | Green indicator (dim / flash) |
| `status_led` | internal | System status indication (blinks on network issues) |

---

## 8. Specifications at a glance

| Item | Value |
| --- | --- |
| MCU | ESP32 (`esp32dev`) |
| Zigbee SoC | EFR32MG21 (EZSP / `ncp-uart-hw`) |
| Serial settings | 115200 / 8 / N / 1, no hardware flow control |
| Zigbee TCP serial port | 6638 |
| ESPHome API port | 6053 |
| OTA port | 3232 |
| Hostname | `zb-gw03.local` |
| Ethernet PHY | LAN8720, addr 1 |
| Framework | Arduino, ESP-IDF 4.4.x (`espressif32@5.4.0` / `~3.20005.0`) |

---

## 9. Troubleshooting

**Q1: Z2M fails with `Failed to connect to tcp://...:6638`**
- Verify the gateway is reachable and the port is open: `nc -vz 192.168.1.50 6638`
- Check that the ESP32 booted correctly (the log should show `stream_server` listening)
- Make sure client isolation / AP isolation is disabled on your router

**Q2: Connects, but the radio does not start (`EZSP not responding`)**
- Most likely the EFR32 is sitting in the bootloader: turn off `Download Mode`, then press `Zigbee Reset`
- Or the EFR32 has no EZSP firmware — flash it as described in section 4.3

**Q3: Dropped bytes / unstable link**
- `stream_server` uses `buffer_size: 128` and the UART `rx_buffer_size` is 256;
  increase both (e.g. 256 / 512) and rebuild
- Avoid running large OTA transfers or verbose logging at the same time

**Q4: `zb-gw03.local` does not resolve after renaming**
- Update `ethernet.use_address` and the mDNS service name to match

**Q5: Can I add WiFi as a backup link?**
- This config is Ethernet-only (LAN8720 occupies GPIO16/17/18/23).
  To use WiFi, remove the `ethernet:` block and add `wifi:` — otherwise the pins conflict.

---

## 10. Repository layout

```
esphome-serial-server/
├── README.md          # English (default, this file)
├── README.zh-CN.md    # 简体中文
├── README.txt         # Original short notes
└── zb-gw03.yaml       # ESPHome configuration (serial server mode)
```

---

## 11. References

- ESPHome documentation: <https://esphome.io/>
- `esphome-stream-server` component: <https://github.com/oxan/esphome-stream-server>
- EZSP firmware (ZigbeeBridge_SM-011-signed):
  <https://github.com/xsp1989/zigbeeFirmware/tree/master/firmware/ZigbeeBridge_SM-011-signed/EZSP>
- Zigbee2MQTT: <https://www.zigbee2mqtt.io/>
- ZHA (Home Assistant): <https://www.home-assistant.io/integrations/zha/>
- Upstream reference project: `syssi/esphome-zb-gw03`

---

## 12. Notes

- The config file contains an **OTA password** and an **API encryption key** — replace both before publishing.
- The device acts as a raw network serial port. Keep it on a trusted LAN and never expose port 6638 to the internet.
