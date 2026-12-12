# ZB-GW03 ESP32 Flashing Guide

**English** | [简体中文](flashing.zh-CN.md)

How to flash the ZB-GW03 Ethernet gateway (ESP32 + EFR32MG21): **first serial flash**, **OTA updates**,
**choosing the right firmware file**, and **replacing the EFR32 Zigbee co-processor firmware**.

Written for ZB-GW03 v1.3 / v1.4 (PCB silkscreen `ZB-GW03-V1.4`). On other revisions, check the pad layout first.

---

## Contents

1. [Know which chip you are flashing](#1-know-which-chip-you-are-flashing)
2. [Hardware and tools](#2-hardware-and-tools)
3. [Wiring (ESP32 serial)](#3-wiring-esp32-serial)
4. [Entering download mode](#4-entering-download-mode)
5. [Method 1: Flash Download Tool (Windows GUI)](#5-method-1-flash-download-tool-windows-gui)
6. [Method 2: esptool command line (recommended)](#6-method-2-esptool-command-line-recommended)
7. [Method 3: ESPHome](#7-method-3-esphome)
8. [Which firmware file to use](#8-which-firmware-file-to-use)
9. [Verify after flashing](#9-verify-after-flashing)
10. [OTA updates](#10-ota-updates)
11. [Flashing the EFR32MG21 (Zigbee co-processor)](#11-flashing-the-efr32mg21-zigbee-co-processor)
12. [Troubleshooting](#12-troubleshooting)
13. [Backup and rollback](#13-backup-and-rollback)
14. [References](#14-references)

---

## 1. Know which chip you are flashing

The board carries two programmable chips. Their **firmware and flashing methods are completely different**, and
mixing them up will leave the device unbootable:

| Chip | Role | Firmware | How to flash |
| --- | --- | --- | --- |
| **ESP32-D0WD-V3** (4 MB flash) | Main controller, runs Tasmota / ESPHome, handles Ethernet, Wi-Fi and serial forwarding | `.factory.bin` / `.bin` | Serial (sections 5 and 6) or OTA |
| **EFR32MG21** (Silicon Labs) | Zigbee co-processor, runs EmberZNet, provides EZSP or Thread RCP | `.ota` / `.gbl` | EFR32 bootloader (section 11), **never with the ESP32 tools** |

A quick rule that works in practice: **a ~300 KB file ending in `.bin.ota` or `.gbl.ota` is EFR32 firmware** —
do not drop it into the ESP32 flashing tool.

The three ESP32 firmware flavours:

| | Tasmota | ESPHome serial server | ESPHome OTBR |
| --- | --- | --- | --- |
| Host software | Built-in web UI, Z2M / ZHA connect to 6638 | Z2M / ZHA connect to 6638 | Self-contained Thread border router |
| EFR32 firmware | EZSP (EmberZNet 6.7.10, EZSP v8) | EZSP | Thread RCP |
| EFR32 baud rate | 115200 | 115200 | 230400 |
| Maturity | Stable | Stable | Experimental |

> ⚠️ The serial server and OTBR modes require **different EFR32 firmware and baud rates**. Switching between them
> means reflashing **both chips** — flashing only one will not work.

---

## 2. Hardware and tools

**Required**

- USB-to-TTL serial adapter, **3.3 V logic** (CP2102, CH340 or FT232 all work) that can supply 3.3 V
- Dupont wires (**≤ 20 cm**; longer wires get unreliable at high baud rates)
- Pin headers + soldering iron: **solder the headers first**. We regularly see failed downloads caused by dupont
  wires merely resting on the pads
- Phillips screwdriver / spudger to open the case and expose the PCB

**Software (pick one)**

- [Flash Download Tool](https://www.espressif.com.cn/zh-hans/support/download/other-tools) (Windows GUI, section 5)
- `esptool` (command line, cross-platform, section 6)
- ESPHome (section 7)

A USB-to-TTL adapter looks like this (note the `3V3 / TXD / RXD / GND` silkscreen):

![USB-to-TTL adapter](images/usb-ttl-adapter.png)

---

## 3. Wiring (ESP32 serial)

Open the bottom cover to expose the PCB and connect to the debug pads on the right-hand side:

![ZB-GW03 v1.4 wiring](images/zb-gw03-v1_4-wiring.png)

| Gateway pad | USB-to-TTL | Notes |
| --- | --- | --- |
| `GND` | `GND` | Common ground, required |
| `TX0` | `RXD` | **Crossed**: gateway TX to adapter RX |
| `RX0` | `TXD` | **Crossed**: gateway RX to adapter TX |
| `IO0` | `GND` | Only shorted to enter download mode; must be removed after flashing |
| `3.3V` | `3.3V` | Optional, see power notes below |

**Power**: prefer powering the gateway from its own USB port (the "power in" connector in the photo). The 3.3 V
output of a small USB-to-TTL adapter usually cannot supply the ESP32's Wi-Fi current peaks — you get repeated
brownout resets and a flash that dies halfway. When powering over the on-board USB port, connect only
`GND / TX0 / RX0` from the adapter.

**Levels**: the ESP32 is a 3.3 V part. Do not use an adapter with 5 V-only outputs, and do not set its jumper to 5 V.

---

## 4. Entering download mode

Order matters: **short IO0 first, then apply power**.

1. Short `IO0` to `GND` with a dupont wire or jumper (the red box "short GND and IO0" in the photo).
2. Plug in USB power. The ESP32 samples IO0 low and enters download mode — **the existing firmware does not run**.
3. Start flashing.

> If you power up first and short IO0 afterwards, the chip has already booted and will **not** enter download mode.
> The flash will fail every time. Power-cycle and start over.

**After flashing**: remove the `IO0`–`GND` short and power-cycle, otherwise the device keeps sitting in download
mode. The status LED lighting up means it booted normally.

---

## 5. Method 1: Flash Download Tool (Windows GUI)

### 5.1 Download

Get the Flash Download Tool from Espressif's download page:

![Espressif download page](images/flash-tool-download.png)

<https://www.espressif.com.cn/zh-hans/support/download/other-tools>

A pre-packaged copy is also distributed by Zhiyi Technology (Baidu Netdisk:
<https://pan.baidu.com/s/1UPJ3_zd_oP3twN_4dWR7Jg?pwd=azoz>, path
`知易科技产品及Zigbee模组资料\ZB-GW03以太网网关\ESP32固件烧录工具.zip`).

### 5.2 Select the chip type

Open the tool, set `ChipType` to **ESP32**, `WorkMode` to **develop**, leave `LoadMode` at **uart**, then click OK:

![Select ESP32 / develop](images/flash-tool-chip-type.png)

### 5.3 File and address

![Flash parameters](images/flash-tool-config.png)

- Tick the firmware file in the first row (e.g. `tasmota32-ZB-GW03-CN.factory.bin`) and set the **address to `0`**
- Keep `SPI SPEED` at **40 MHz** and `SPI MODE` at **DIO**
- Tick **DoNotChgBin** (do not rewrite the flash parameters inside the image, keep the file as-is)
- Pick the real serial port under `COM` (check Device Manager, e.g. `COM5`)
- `BAUD` **460800** is recommended. The 921600 default tends to fail with longer dupont wires or cheap adapters;
  drop to 115200 if it does
- Leave everything else at its default

### 5.4 Start

Click **START** and wait for the progress bar to finish and the status to turn green **FINISH**:

![Flash finished](images/flash-tool-finish.png)

When `DETECTED INFO` on the right shows `flash devid 4016h / QUAD;32Mbit / 40 MHz`, the tool has correctly detected
the 4 MB flash. If that panel stays empty and the left side sits at "waiting for sync", see
[section 12](#12-troubleshooting).

---

## 6. Method 2: esptool command line (recommended)

The command line is easier to script and batch, and it lets you take a backup first.

```bash
pip install esptool
```

### 6.1 Back up the whole flash first (strongly recommended)

The original firmware cannot be recovered once erased. Dump the full 4 MB before the first flash:

```bash
esptool --chip esp32 --port COM5 --baud 460800 read_flash 0x0 0x400000 zb-gw03-backup.bin
```

- On Linux / macOS the port is `/dev/ttyUSB0` or `/dev/ttyACM0`; on Windows it is `COM3`, `COM5`, …
- Reading the full 4 MB takes roughly 1–7 minutes, which is normal
- Keep the backup safe — you need it for a rollback (see [section 13](#13-backup-and-rollback))

### 6.2 Erase and write the merged image

```bash
esptool --chip esp32 --port COM5 erase_flash
esptool --chip esp32 --port COM5 --baud 460800 write_flash 0x0 tasmota32-ZB-GW03-CN.factory.bin
```

- `erase_flash` is optional. A factory image written at `0x0` overwrites bootloader, partition table and
  application anyway, but erasing once avoids odd problems from leftover partitions
- Before each command, if the chip is already running, **re-enter download mode** (power off → short IO0 → power on)
- After the upload reaches 100% esptool goes quiet for a few seconds while it verifies — **do not interrupt it**

### 6.3 Writing an application-only image

If the device already uses a safeboot / OTA layout and you only want to replace the application (`*.bin`, not
factory), use:

```bash
esptool --chip esp32 --port COM5 --baud 460800 write_flash 0x10000 tasmota32-ZB-GW03-CN.bin
```

The `0x10000` address is tied to the firmware's partition table. If you are unsure about the layout, **write the
factory image at `0x0`** — that is always safe.

---

## 7. Method 3: ESPHome

Two ESPHome configurations live in this repository:

| Mode | Folder | Notes |
| --- | --- | --- |
| Zigbee serial server | [`esphome/esphome-serial-server`](../esphome/esphome-serial-server) | UART over TCP on port 6638 for Z2M / ZHA |
| OpenThread border router | [`esphome/esphome-otbr`](../esphome/esphome-otbr) | Experimental |

First flash (serial already wired, device in download mode):

```bash
cd esphome/esphome-serial-server
esphome run zb-gw03.yaml
```

ESPHome asks whether to use serial or OTA — choose serial. The flash addresses are handled automatically.

You can also open <https://web.esphome.io> in Chrome / Edge and flash the first image straight from the browser,
without installing ESPHome locally.

> ⚠️ **Do not write the `firmware.bin` produced by ESPHome to `0x0` with Flash Download Tool.** ESPHome's output is
> an application image that depends on a separate bootloader (`0x1000`), partition table (`0x8000`) and NVS
> (`0xe000`). A manual flash has to write all four addresses, so just use `esphome run` / `web.esphome.io` and let
> it handle that.

Once flashed you can switch to OTA (section 10) and remove the soldered wires.

> The serial server build additionally ships the `efr32_ota` component: the web UI shows an
> **EFR32MG21 firmware upgrade** card that uploads an `.ota` straight to the Zigbee co-processor — no need to open
> the case and wire up serial (see [11.2](#112-method-a-esphome-serial-server-recommended)). That capability only
> exists in the firmware released by this project; builds you compile yourself from upstream ESPHome do not have it.

---

## 8. Which firmware file to use

| File name | Typical size | Contents | When to use |
| --- | --- | --- | --- |
| `*.factory.bin` | 1.5–2 MB | bootloader + partition table + application, merged | **First serial flash, address `0x0`** |
| `*.bin` | 1–2 MB | Application image only | OTA / web UI upload; also serial `0x10000` on a safeboot layout |
| `*.bin.gz` | Smaller | gzip-compressed application image | OTA only |
| `*.bin.ota` / `*.gbl.ota` | ~300 KB | EFR32MG21 co-processor firmware | EFR32 bootloader (section 11); under Tasmota, upload it on the upgrade page (11.4) |

Additional notes:

- Real file names may differ from the screenshots — **always trust the actual firmware file**
- Unpack `gz` / `tar` / `zip` / `rar` archives first; never flash an archive
- The language is the file name suffix: `EN` English, `CN` Simplified Chinese, `TW` Traditional Chinese, `DE` German,
  `FR` French, …
- `SHA256SUMS.txt` can be used to verify the download
- The Tasmota build bakes the module template, GPIO layout, Zigbee and Ethernet settings in at compile time, so
  **no manual template configuration is needed after flashing**

---

## 9. Verify after flashing

1. Remove the `IO0`–`GND` short and power-cycle.
2. The status LED lights up / blinks.

**Tasmota**

- On first boot it raises a Wi-Fi AP named `tasmota-XXXXXX-XXXX`; join it and open <http://192.168.4.1> to enter
  your Wi-Fi credentials
- With an Ethernet cable plugged in, the port gets an IP over DHCP — look for it in your router's client list
- Serial log baud rate is 115200

**ESPHome**

- Open `http://zb-gw03.local` (or the Ethernet IP) in a browser for the web UI
- Serial server on port `6638`, ESPHome OTA on port `3232`

**Zigbee side**

- Z2M / ZHA connect with `tcp://<IP>:6638` (Z2M) or `socket://<IP>:6638` (ZHA), adapter type `ezsp`, baud rate 115200
- If you can read the coordinator version, the EFR32 firmware is fine too

---

## 10. OTA updates

**Tasmota**: web UI → *Firmware Upgrade* → upload `*.bin` (**never** `factory.bin`). A `.bin.gz` works too if
present. The same page is also used to upload an EFR32 `.ota` — Tasmota dispatches by file type, see
[11.4](#114-method-c-upgrade-the-efr32-from-the-tasmota-web-ui).

**ESPHome**:

```bash
esphome run zb-gw03.yaml     # choose OTA
```

Or the OTA page in the web UI (port 3232).

**Tasmota safeboot layout** (used for large images such as Matter builds): `app0` 2880 KB + `safeboot` 832 KB +
`spiffs` 320 KB. In this layout `Upgrade 1` reboots into safeboot first, downloads the `.bin` into `app0`, then
reboots into the new firmware with Wi-Fi / template / Zigbee settings preserved.

> An application-image OTA only touches the ESP32 application area and **never** the EFR32. For Zigbee firmware
> updates go to section 11.

---

## 11. Flashing the EFR32MG21 (Zigbee co-processor)

### 11.1 When you need this

- Changing the Zigbee firmware type: EZSP coordinator ↔ Thread RCP ↔ Zigbee router
- Corrupted EFR32 firmware — Z2M / ZHA report `Failed to connect to EZSP` or `ash` errors
- Upgrading EmberZNet (Tasmota only supports EZSP v8; tested with EmberZNet 6.7.10.0)

The EFR32 has a built-in Gecko Bootloader that accepts `.gbl` / `.ota` images over **XMODEM** on its UART, so no
external programmer is required.

### 11.2 Method A: ESPHome serial server (recommended)

> ⚠️ **This requires the ESPHome firmware released by this project.** EFR32 upgrade support is not part of ESPHome
> itself: `efr32_ota` is a local component, the web UI card is injected via `js_include: addons.js`, and `uart_tcp`
> is a local fork (it adds `acquire()/release()` so forwarding pauses during an upgrade). With a serial server build
> you compiled yourself from upstream ESPHome, port 6638 shows no `BL >` menu and the web UI has no upgrade card.

**A1: upload from the web UI (simplest)**

1. Open `http://zb-gw03.local` (or the Ethernet IP) and log in with the credentials configured in the firmware
2. Find the **EFR32MG21 firmware upgrade** card, select the `.ota` file and upload it
3. The image is staged in a free app partition on the ESP32 (1536 kB limit in this configuration), then the EFR32 is
   reset into the Gecko Bootloader and written over **XMODEM-CRC**
4. Success means a valid **ASH RSTACK** came back from the NCP — a finished transfer alone does not count. Progress
   is available at `GET /api/efr32/ota/status`
5. Forwarding on 6638 pauses during the upgrade and resumes afterwards, so **Z2M does not need to be disconnected**

**A2: telnet 6638 + xmodem (manual, for debugging)**

Tools:

```bash
# Debian / Ubuntu
apt-get install telnet lrzsz
# macOS
brew install telnet lrzsz
```

Steps:

1. In the ESPHome device panel in Home Assistant, turn the **Download Mode** switch on, then toggle **Zigbee Reset**
   once. The module enters its bootloader.
2. telnet to port 6638 and choose `1` (upload gbl):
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
3. **In a second terminal**, send the firmware with `sx` (on macOS use `lsx`, same flags):
   ```bash
   sx -vv -X -b --tcp-client 192.168.132.225:6638 ncp-uart-sw_7.4.3.0_115200.ota
   ```
   The transfer ends with `Transfer complete`.
4. Close the telnet session with `Ctrl+]` then `quit`.
5. Turn **Download Mode** off in the device panel and toggle **Zigbee Reset** again — the module boots the new
   firmware.

> The `115200` in the file name is the UART baud rate and must match the ESP32 side (115200 for the serial server,
> 230400 for OTBR). Flashing a firmware built for the wrong baud rate leaves the module unreachable.

### 11.3 Method B: turn the coordinator into a Zigbee router

Use the ZB-GW03 as a Zigbee router (to extend mesh coverage) instead of a coordinator:

1. Make sure Home Assistant (ZHA) no longer uses the device as its coordinator
2. Flash the router ESPHome configuration: `esphome run router-example.yaml`
3. Install `lrzsz` (as above)
4. Download the router firmware:
   ```bash
   wget https://github.com/xsp1989/zigbeeFirmware/blob/master/firmware/ZigbeeBridge_SM-011-signed/Router-Singed/efr32mg21_zigbee_router_6.7.10.ota
   ```
5. Turn **Download Mode** on → toggle **Zigbee Reset** → turn **Download Mode** off
6. telnet to 6638, press return, then `1` for `upload gbl`
7. Upload from another terminal:
   ```bash
   sx -vv -X -b --tcp-client 192.168.132.230:6638 efr32mg21_zigbee_router_signed-6.7.10.gbl.ota
   ```
8. Restart the module (`Zigbee Reset` or `Restart`)
9. Enable pairing: press **Enable Pairing Mode** in the device panel, or hold the physical reset button inside the
   hole next to the USB connector with a paper clip
10. In the coordinator (ZHA / Z2M) click "Add device" to join

### 11.4 Method C: upgrade the EFR32 from the Tasmota web UI

You do not need to switch to ESPHome when running Tasmota. Tasmota's **Firmware Upgrade** page recognises `.ota`
files and hands them to the EFR32's Gecko Bootloader over UART. Two conditions must be met.

**Condition 1: it must be running in Zigbee2Tasmota (Z2T) mode, not UART TCP mode**

Tasmota offers two mutually exclusive ways to run a Zigbee gateway, and the EFR32 can only be upgraded in Z2T mode:

| Mode | Template GPIO functions | How clients connect |
| --- | --- | --- |
| **Zigbee2Tasmota (Z2T)** | `Zigbee Tx` / `Zigbee Rx` | Tasmota manages the Zigbee network itself, over MQTT |
| **UART TCP passthrough (Ser2Net)** | `TCP Tx` / `TCP Rx` | Z2M / ZHA connect to `tcp://<IP>:8888` |

If the device currently runs the TCP passthrough mode, uploading an `.ota` will always fail. Switch back to Z2T first:

- Open **Configuration → Configure Template** and change the GPIOs marked `TCP Tx` / `TCP Rx` to
  `Zigbee Tx` / `Zigbee Rx` (on the ZB-GW03 that is `GPIO2` = Zigbee Tx, `GPIO4` = Zigbee Rx), save and reboot
- Alternatively restore the default ZB-GW03 template and reboot

After the reboot, the console should show lines starting with `ZIG:` / `ZbState`, which means Zigbee2Tasmota has
taken over the UART. If those lines never appear you are still in passthrough mode or the template did not apply,
and the upload will keep failing with a signature error.

**Condition 2: the Tasmota version must be old enough**

Recent Tasmota versions have broken support for flashing the Zigbee module (documented as *Zigbee module flashing is
broken in recent versions of Tasmota*, Tasmota issue #23001). If you keep getting a signature error, drop back to
**v12**, which is known to work: `tasmota/v12.2.0`, `v12.3.1`, `v12.4.0`, using
`ETH/firmware/tasmota32-ZB-GW03-XX.bin` (`.bin` for an OTA update, `.factory.bin` from the same folder for a serial
flash).

<https://github.com/xsp1989/ZB-GW03_firmware/tree/master/tasmota>

**Procedure**

1. Back up the configuration first: **Configuration → Backup Configuration** (you will restore it later)
2. Make sure Z2T mode is active and the device has rebooted (the console must show `ZIG:` lines)
3. **Download** the `.ota` file locally. Do not put the GitHub URL into OTA URL — that goes through the ESP32 OTA
   path and fails immediately with `Upgrade Failed`
4. Open **Firmware Upgrade → Upgrade by file upload**, select the `.ota` and click **Start upgrade**
5. Wait a few minutes and do not cut power. Tasmota reboots automatically when it is done
6. Restore the configuration saved in step 1 if needed
7. In the console, `ZbState {"Status":0,"Message":"Started"}` means the module booted the new firmware
8. **If the device was feeding Z2M via `tcp://<IP>:8888`, switch the template back to `TCP Tx` / `TCP Rx` and reboot**,
   otherwise Z2M cannot connect

**`Upload Failed. Invalid file signature`**

Check in this order:

1. Is it still in UART TCP mode? Switch back to Z2T and confirm `ZIG:` lines in the console (condition 1)
2. Change the Tasmota version — drop back to v12 (condition 2)
3. Some versions need `Reset 1` in the console to clear the settings before an upload succeeds. **Back up the
   configuration first**, restore it after the upgrade

> ⚠️ `Reset 1` wipes Tasmota settings and Zigbee-related data; replacing the EFR32 firmware can also clear the
> coordinator network data, so already-paired devices have to join again. Confirm that re-pairing is acceptable
> before doing this in production.

**Note**: if the goal is to use the `ember` adapter in Z2M (recent Z2M releases deprecated the `ezsp` driver), the
EFR32 needs 7.4.x EZSP firmware such as `ncp-uart-sw-7.4.5.0_115200.ota`
(<https://github.com/xsp1989/zigbeeFirmware/tree/master/firmware/ZigbeeBridge_SM-011-signed>).

Discussion of the issues above: <https://github.com/xsp1989/ZB-GW03_firmware/issues/9>.

---

## 12. Troubleshooting

**Stuck at "waiting for sync" / `Connecting....` never returns**

Check in this order:

1. Is the power supply adequate? (power from the on-board USB port, not the adapter's 3.3 V pin)
2. Are `TX0` / `RX0` swapped? (gateway TX → adapter RX)
3. Is `IO0` really grounded? (loose dupont wires and unsoldered headers are the most common causes)
4. If all of the above is fine: **disconnect all power (including the serial adapter), keep IO0 grounded, then power
   up again**

**Flash fails halfway / verify error**

- Lower the baud rate: 921600 → 460800 → 115200
- Shorten the dupont wires to 20 cm or less
- Use a good USB cable and avoid USB hubs

**Boots but no AP / does not start**

- Is `IO0` still tied to GND? It must be removed before power-cycling
- Did you write an application image (`*.bin`) at `0x0`? You must use `*.factory.bin`
- Did you accidentally flash an EFR32 `.ota` file?
- Connect serial at 115200 and look for boot loops / brownout messages

**Boots but Zigbee does not connect**

- EFR32 firmware type does not match the ESP32 side (EZSP vs RCP, 115200 vs 230400 baud)
- Check the GPIOs: Zigbee UART is `GPIO4` (RX) / `GPIO2` (TX), reset `GPIO13`, boot `GPIO12`
- Under Tasmota, do not apply the `Sonoff_ZBPro.autoconf` template, or Zigbee will not start

**Tasmota reports `Invalid file signature` when uploading an `.ota`**

- See [11.4](#114-method-c-upgrade-the-efr32-from-the-tasmota-web-ui): switch back to Zigbee2Tasmota (Z2T) mode
  first, then consider dropping back to v12

**Ethernet does not work**

- LAN8720 with `phy_addr: 1`, 50 MHz clock output on `GPIO17`, PHY power enable on `GPIO16`
- Try another cable / switch port and make sure DHCP works on the other end

---

## 13. Backup and rollback

`zb-gw03-backup.bin` from section 6.1 is a full 4 MB image and can be written back at any time to return the device
to its factory firmware:

1. Power off → short `IO0` to `GND` → power on to enter download mode
2. Write it back:
   ```bash
   esptool --chip esp32 --port COM5 --baud 460800 write_flash 0x0 zb-gw03-backup.bin
   ```
3. esptool is silent for a few seconds after 100% while it verifies — be patient and do not unplug
4. Remove the `IO0` short and power-cycle

> A rollback only restores the ESP32. If the EFR32 firmware was changed earlier, flash the matching Zigbee firmware
> back as described in section 11.

---

## 14. References

- Espressif Flash Download Tool: <https://www.espressif.com.cn/zh-hans/support/download/other-tools>
- esptool: <https://github.com/espressif/esptool>
- syssi/esphome-zb-gw03 flashing guide: <https://github.com/syssi/esphome-zb-gw03/blob/main/docs/flashing.md>
- syssi/esphome-zb-gw03 router conversion: <https://github.com/syssi/esphome-zb-gw03/blob/main/docs/router.md>
- gnatali/tasmota32-zbgw03-matter first install over serial:
  <https://github.com/gnatali/tasmota32-zbgw03-matter#first-install-over-serial>
- Upgrading the EFR32 under Tasmota (incl. `Invalid file signature`):
  <https://github.com/xsp1989/ZB-GW03_firmware/issues/9>
- ZB-GW03 Tasmota template and Zigbee module flashing notes: <https://templates.blakadder.com/ewelink_ZB-GW03>
- Zhiyi Technology, *ZB-GW03 firmware flashing instructions* (source of the wiring photo and tool screenshots)

---

*This document is based on the original Zhiyi Technology flashing instructions, extended with esptool backup and
rollback, ESPHome flashing, and EFR32 co-processor firmware replacement. Flashing carries risk — double-check your
wiring before applying power.*
