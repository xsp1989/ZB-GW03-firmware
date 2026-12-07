# ZB-GW03 · ESPHome Serial Server

**English** | [简体中文](README.zh-CN.md)

Turn the **ZB-GW03** (ESP32 + LAN8720 Ethernet + on-board EFR32MG21 Zigbee radio) into an ESPHome device that
exposes the Zigbee coordinator over the network. The Zigbee stack still runs on the EFR32MG21 (EZSP /
`ncp-uart-hw` firmware); the ESP32 only bridges **Ethernet → UART** and controls the reset / boot pins.

The radio is reachable in three ways:

- **UART-to-TCP bridge** on port **6638** — Zigbee2MQTT or ZHA connects over raw TCP.
- **ESPHome serial proxy** over the native API — for serialx / aioesphomeapi clients.
- **Web UI** on port **80** — management page plus the EFR32MG21 firmware upgrade panel.

---

## 1. How it works

```
uart_tcp (TCP 6638) -----------+
                               |
serial_proxy (API 6053) -------+--> UART 115200 --> EFR32MG21 (EZSP)
                               |    + ezsp_proxy_tap
web_server (HTTP 80) ----------+
    + efr32_ota
```

- `uart_tcp` is a local fork of ESPHome's built-in component. It adds `acquire()` / `release()`, so `efr32_ota`
  can pause forwarding in both directions while it talks to the EFR32 bootloader.
- `serial_proxy` is a local fork of the upstream serial proxy (same API protocol and component name). It can hand
  the UART over exclusively and reports TX overflows explicitly instead of silently truncating bytes.
- `ezsp_proxy_tap` acknowledges EZSP/ASH frames on behalf of the NCP when the serial proxy client uses PROTOCOL
  mode, so a slow gateway-to-client link does not make the NCP reset on timeout.
- `efr32_ota` stages the uploaded EFR32 image in the spare ESP32 app partition, pulls the EFR32 into the Gecko
  bootloader, transfers the image over XMODEM-CRC and verifies it by waiting for a valid ASH RSTACK.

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
| Ethernet REF_CLK | GPIO17 (OUT) | 50 MHz clock output |
| Ethernet PHY Power | GPIO16 | PHY power enable |
| Status LED | GPIO15 | Inverted, ESPHome `status_led` |
| Green indicator | GPIO14 (LEDC) | Dimmable, inverted |
| I²C SDA / SCL | GPIO33 / GPIO32 | 50 kHz bus, scan enabled |

- MCU: **ESP32** (`esp32dev`, 4 MB flash, **ESP-IDF** framework)
- PHY: **LAN8720**, `phy_addr: 1`
- Hostname: `zb-gw03.local`

---

## 3. Network services & ports

| Service | Port | Purpose |
| --- | --- | --- |
| `uart_tcp` server | **6638** | Raw Zigbee serial passthrough for Zigbee2MQTT / ZHA |
| Web UI | **80** | Native ESPHome page, digest auth, EFR32 upgrade panel |
| ESPHome API | 6053 | Native API (encrypted); serial proxy and Home Assistant integration |
| ESPHome OTA | 3232 | Wireless ESP32 firmware updates |
| Web OTA | 80 | `http://<ip>/update` (web_server OTA platform) |

The device is reachable as `zb-gw03.local`. Port 6638 is a plain TCP bridge and is not announced through mDNS; use
the IP address or hostname.

---

## 4. Quick start

### 4.1 Prerequisites

- ESPHome **2026.11 or newer** — the config uses the `clk:` block and the standalone `safe_mode` component
  (CI builds with 2026.11.2)
- First flash: USB-TTL adapter or the on-board USB port (depending on hardware revision). Wire 3V3 / GND / TX / RX
  and put the ESP32 into download mode.

### 4.2 Build & flash the ESP32

```bash
# run from this directory
esphome run zb-gw03.yaml
```

Or flash a prebuilt image from the GitHub release:

```bash
esptool.py --chip esp32 --baud 460800 write_flash 0x0 'zb-gw03-<version>.factory.bin'
```

For later updates use `zb-gw03-<version>.ota.bin` through the ESPHome dashboard, `esphome upload`, or the web UI.

> The EFR32 boot pin (GPIO12) and nRST (GPIO13) are driven by the ESP32. `on_boot` turns `Download Mode` off and
> pulses `Zigbee Reset`, so the radio starts in normal operating mode.

### 4.3 Flash EZSP firmware to the EFR32MG21

ESPHome only provides the network bridge; **the Zigbee stack must be flashed separately**:

- Firmware source:
  <https://github.com/xsp1989/zigbeeFirmware/tree/master/firmware/ZigbeeBridge_SM-011-signed/EZSP>
- Use a `.gbl` image from the **EZSP** folder (SM-011 / EFR32MG21 coordinator, `ncp-uart-hw`, 115200 baud).

**Option A — web UI (recommended):**

1. Open `http://zb-gw03.local/` and sign in (credentials are set in `web_server.auth`).
2. In **EFR32MG21 firmware upgrade**, choose the `.gbl` / `.ebl` / `.ota` / `.bin` file and start the upgrade.
3. The component takes the UART away from `uart_tcp` and `serial_proxy` automatically, drives the EFR32 into its
   bootloader, writes the image and verifies it. Zigbee traffic is interrupted for about 1–2 minutes; do not power
   off the gateway during the upgrade.

**Option B — manual passthrough:**

1. Turn on `Zigbee Download Mode` (GPIO12 low), then reset the EFR32.
2. Flash the `.gbl` with a tool such as `universal-silabs-flasher`.
3. Turn `Download Mode` off and press `Zigbee Reset` (or the on-board button).

The upgrade panel uses these endpoints (same auth as the web UI):

```bash
curl --digest -u 'admin:<password>' -F "file=@ncp-uart-hw.gbl" http://zb-gw03.local/api/efr32/ota
curl --digest -u 'admin:<password>' http://zb-gw03.local/api/efr32/ota/status
curl --digest -u 'admin:<password>' http://zb-gw03.local/api/efr32/info
```

### 4.4 Static IP

DHCP is used by default. To pin a static address, extend the `ethernet` block:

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

## 5. Connecting Zigbee2MQTT

Point the adapter at the gateway's **TCP serial** endpoint:

```yaml
serial:
  port: tcp://192.168.1.50:6638
  adapter: ember
  baudrate: 115200
  rtscts: false
```

Key points:

- The port must be `tcp://<gateway-ip>:6638` — **do not** use `/dev/ttyUSB0`
- `adapter` is `ember` for EmberZNet (older z2m releases used `ezsp`)
- `pan_id` / `network_key` are generated on first pairing; back up `database.db`
- Zigbee2MQTT does **not** support the ESPHome serial proxy; always use the TCP bridge
- Use wired Ethernet; do not run the coordinator link over Wi-Fi

---

## 6. Connecting ZHA (Home Assistant)

ZHA natively supports serial servers (EZSP over TCP):

1. Settings → Devices & Services → Add Integration → **ZHA**
2. Enter the device path manually: `socket://192.168.1.50:6638`
3. Baud rate `115200`, no hardware flow control
4. Choose the **EZSP / EmberZNet** radio type

> Add `zha-quirks` handling only if you need custom device support.

---

## 7. ESPHome serial proxy (serialx)

`serial_proxy` exposes the same UART over the ESPHome native API (port 6053, encryption enabled). Clients must
support the ESPHome serial proxy protocol, for example `serialx` or `aioesphomeapi`; it is not a plain TCP socket, so
Zigbee2MQTT cannot use it.

- Instance name: `ZB-GW03 Zigbee EZSP`, port type `TTL`.
- Set the port to **PROTOCOL** mode to enable `ezsp_proxy_tap`; the tap acknowledges ASH frames so the NCP does not
  reset while waiting for a slow client.
- If a client is connected while `efr32_ota` runs, the proxy keeps the subscription but pauses traffic until the
  upgrade releases the port.

---

## 8. Web UI and EFR32 OTA

`web_server` version 3 serves the native page on port 80. `js_include: addons.js` adds an **EFR32MG21 firmware
upgrade** card (the file is compiled into the firmware and served as `/0.js`).

Endpoints (same auth as the web UI):

| Method | Path | Purpose |
| --- | --- | --- |
| GET | `/api/efr32/info` | Module information |
| GET | `/api/efr32/ota/status` | Upgrade state and progress (JSON) |
| POST | `/api/efr32/ota` | `multipart/form-data` upload, field `file` |

The uploaded image is staged in the spare ESP32 app partition (maximum 1536 kB in this config). The EFR32 is reset,
put into the Gecko bootloader, written with XMODEM-CRC and verified by waiting for the NCP's ASH RSTACK. A transfer
that merely reaches the end is not reported as success.

---

## 9. ESPHome entities

| Entity | Type | Purpose |
| --- | --- | --- |
| `Zigbee Reset` | switch | Pulses nRST low for 10 ms to reset the EFR32 |
| `Zigbee nRST` | switch (internal) | Raw reset line; normally not used directly |
| `Zigbee Download Mode` | switch | Pulls GPIO12 low to put the EFR32 into its bootloader |
| `Zigbee Reset Button` | binary_sensor | On-board button: leaves download mode and resets the radio |
| `Restart` | switch | Reboots the ESP32 |
| `Green LED` | light | Green indicator (dim / flash) |
| `status_led` | internal | System status indication (blinks on network issues) |

---

## 10. Specifications at a glance

| Item | Value |
| --- | --- |
| MCU | ESP32 (`esp32dev`, 4 MB flash) |
| Framework | ESP-IDF (ESPHome 2026.11 or newer) |
| Zigbee SoC | EFR32MG21 (EZSP / `ncp-uart-hw`) |
| Serial settings | 115200 / 8 / N / 1, no hardware flow control |
| Zigbee TCP serial port | 6638 (`uart_tcp`) |
| Web UI | 80 (digest auth) |
| ESPHome API port | 6053 (encrypted) |
| ESPHome OTA port | 3232 (plus web_server OTA) |
| Hostname | `zb-gw03.local` |
| Ethernet PHY | LAN8720, addr 1, CLK_OUT on GPIO17 |

---

## 11. Troubleshooting

**Q1: Z2M fails with `Failed to connect to tcp://...:6638`**
- Verify the gateway is reachable and the port is open: `nc -vz 192.168.1.50 6638`
- Check that the ESP32 booted correctly (the log should show `uart_tcp` listening)
- Make sure client isolation / AP isolation is disabled on your router

**Q2: The gateway connects, but Z2M still reports a serial error**
- Zigbee2MQTT cannot use the ESPHome serial proxy; use `tcp://<ip>:6638` with `adapter: ember`
- Do not configure a local serial device such as `/dev/ttyUSB0`

**Q3: Connects, but the radio does not start (`EZSP not responding`)**
- Most likely the EFR32 is sitting in the bootloader: turn off `Download Mode`, then press `Zigbee Reset`
- Or the EFR32 has no EZSP firmware — flash it as described in section 4.3

**Q4: The log reports `TX buffer full ... dropped N bytes`**
- This is the serial proxy fork reporting an overflow explicitly instead of silently truncating
- Raise `uart.tx_buffer_size` (512 by default here) or pace the client; avoid bursts larger than the buffer

**Q5: EFR32 upgrade upload is rejected**
- Check the extension (`.gbl` / `.ebl` / `.ota` / `.bin`), the web UI login and that the image is below
  `max_upload_size` (1536 kB here)
- Query `/api/efr32/ota/status` for the failure reason

**Q6: `zb-gw03.local` does not resolve**
- Use the IP address directly, and check `ethernet.use_address` / `domain`
- Some routers block mDNS between VLANs or guest networks

**Q7: Can I add WiFi as a backup link?**
- This config is Ethernet-only (LAN8720 occupies GPIO16/17/18/23). To use WiFi, remove the `ethernet:` block and add
  `wifi:` — otherwise the pins conflict.

**Q8: The build fails because `addons.js` is missing**
- `web_server.js_include` requires the file to exist next to `zb-gw03.yaml`; commit it to the repository

**Q9: The CI workflow did not publish a release**
- The version is read from `esphome.project.version`; bump it in `zb-gw03.yaml`
- An existing `esphome-v<version>` release is skipped on purpose — run the workflow manually with `force` to rebuild it

---

## 12. Repository layout

```
esphome-serial-server/
├── README.md          # English (default, this file)
├── README.zh-CN.md    # 简体中文
├── README.txt         # Original short notes
├── addons.js          # EFR32MG21 upgrade card for the web UI
├── zb-gw03.yaml       # ESPHome configuration
└── components/
    ├── efr32_ota/     # EFR32 firmware upgrade over the web server
    ├── ezsp_proxy_tap/ # ASH acknowledgement proxy
    ├── serial_proxy/  # Maintained serial proxy (exclusive access)
    └── uart_tcp/      # uart_tcp fork with acquire()/release()
```

---

## 13. Automated build & release

`.github/workflows/esphome-serial-server.yml` builds this project and publishes a GitHub release:

- **Triggers**: push to `main` when `esphome/esphome-serial-server/**` (or the workflow) changes, and manual
  `workflow_dispatch`.
- **Version**: read from `esphome.project.version`, producing tag `esphome-v<version>`.
- **Toolchain**: ESPHome `2026.11.2` by default; the manual run accepts another version.
- **Assets**: `zb-gw03-<version>.factory.bin`, `.ota.bin`, `.bin`, the YAML file and `SHA256SUMS.txt`.
- **Existing releases are skipped** unless the manual run enables `force`.

To publish a release, bump the version and push:

```yaml
esphome:
  project:
    version: 2.1.1
```

---

## 14. References

- ESPHome documentation: <https://esphome.io/>
- ESPHome serial proxy (upstream): <https://esphome.io/components/serial_proxy.html>
- EZSP firmware (ZigbeeBridge_SM-011-signed):
  <https://github.com/xsp1989/zigbeeFirmware/tree/master/firmware/ZigbeeBridge_SM-011-signed/EZSP>
- Zigbee2MQTT: <https://www.zigbee2mqtt.io/>
- ZHA (Home Assistant): <https://www.home-assistant.io/integrations/zha/>
- Upstream reference project: `syssi/esphome-zb-gw03`

---

## 15. Notes

- The config file contains a **web UI password**, an **OTA password** and an **API encryption key** — replace all of
  them before publishing.
- The device acts as a raw network serial port. Keep it on a trusted LAN and never expose port 6638 to the internet.
- The ESP32 firmware does not contain the Zigbee stack; the EFR32MG21 has to be flashed separately.
