# ZB-GW03 · ESPHome OpenThread Border Router (OTBR)

**English** | [简体中文](README.zh-CN.md)

Turn the **ZB-GW03** (ESP32 + LAN8720 Ethernet + on-board EFR32MG21) into a standalone
**OpenThread Border Router**: the ESP32 runs the Thread stack and the Border Router role,
while the EFR32MG21 runs **RCP** (Radio Co-Processor) firmware and only handles the 802.15.4 radio.

> ⚠️ **Experimental.** This configuration is not stable yet. Expect rough edges, missing features,
> and behaviour changes between ESPHome releases. Do not deploy it in a production or
> "must not break" environment.

> ❗ **Key limitation:** ESPHome does not implement the **OTBR REST API**, so this device
> **cannot** be added to Home Assistant's *OpenThread Border Router* integration/add-on.
> It forms and runs its own Thread network, but HA cannot manage it through the OTBR panel.

---

## 1. What this mode does

```
        ┌──────────────────────────── ESP32 (ESPHome) ────────────────────────────┐
        │  OpenThread FTD  +  Border Router role                                  │
        │  ┌──────────────┐   UART 230400 (Spinel)   ┌──────────────────────────┐ │
        │  │ Thread stack │ ◄──────────────────────► │  RCP driver              │ │
        │  └──────┬───────┘   RX=GPIO4 TX=GPIO2      └────────────┬─────────────┘ │
        │         │                                                │ nRST=GPIO13   │
        └─────────┼────────────────────────────────────────────────┼───────────────┘
                  │ IPv6 backbone (Ethernet / LAN8720)             │
        ┌─────────▼─────────┐                          ┌───────────▼──────────────┐
        │  LAN / IPv6 LAN   │                          │  EFR32MG21 + ot-rcp FW   │
        │  (router, hosts)  │                          │  802.15.4 radio only     │
        └───────────────────┘                          └───────────┬──────────────┘
                                                                   │ 802.15.4
                                                       ┌───────────▼──────────────┐
                                                       │  Thread mesh (nodes)     │
                                                       └──────────────────────────┘
```

- **ESP32**: runs the OpenThread stack as an **FTD** (Full Thread Device) with the Border Router role,
  and bridges Thread to the LAN over **IPv6 on Ethernet**.
- **EFR32MG21**: runs `ot-rcp` firmware and acts purely as the radio, driven over UART using Spinel
  at **230400** baud.
- **Border Router backbone**: `ethernet` (LAN8720). WiFi is present in the file but commented out.

---

## 2. OTBR mode vs. Zigbee serial-server mode

The same hardware supports two completely different firmwares — pick one:

| | **OTBR (this folder)** | **Zigbee serial server** (`../esphome-serial-server`) |
| --- | --- | --- |
| Protocol | Thread / OpenThread | Zigbee (EmberZNet) |
| ESP32 role | Runs the Thread stack itself | Pure TCP↔UART bridge |
| EFR32 firmware | **`ot-rcp`** (RCP) | **EZSP** (`ncp-uart-hw`) |
| UART baud | **230400** | 115200 |
| Host software | None needed (self-contained) | Zigbee2MQTT / ZHA |
| HA integration | ❌ not possible (no REST API) | ✅ via Z2M / ZHA |
| Stability | Experimental | Stable / widely used |
| Framework | ESP-IDF | Arduino |

> The two firmwares need **different EFR32 images**. Switching modes means reflashing both chips.

---

## 3. Hardware & pin mapping

| Function | ESP32 GPIO | Notes |
| --- | --- | --- |
| RCP UART RX | GPIO4 | From EFR32 TX, **230400** 8N1 |
| RCP UART TX | GPIO2 | To EFR32 RX |
| RCP reset | GPIO13 | Toggled by the `openthread` component |
| EFR32 Boot / Download Mode | GPIO12 | Pull low for bootloader (RCP flashing) |
| Zigbee Reset Button | GPIO34 | On press → forces `download_mode` off |
| Ethernet MDC | GPIO23 | LAN8720 |
| Ethernet MDIO | GPIO18 | LAN8720 |
| Ethernet REF_CLK | GPIO17 | `CLK_OUT` mode |
| Ethernet PHY Power | GPIO16 | PHY power enable |
| Status LED | GPIO15 | Inverted, `status_led` |
| Green indicator | GPIO14 (LEDC) | Dimmable, inverted |
| I²C SDA / SCL | GPIO33 / GPIO32 | Bus declared, 50 kHz, scan enabled |

- MCU: **ESP32** (`esp32dev`, 4 MB flash, **ESP-IDF** framework)
- PHY: **LAN8720**, `phy_addr: 1`
- Hostname: `zb-gw03.local`, IPv6 explicitly enabled via the `network:` block

---

## 4. OpenThread configuration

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

  network_key: !secret zb_gw03__encryption_key
```

| Parameter | Current value | Meaning |
| --- | --- | --- |
| `device_type` | `FTD` | Full Thread Device — required for a border router |
| `channel` | `26` | 802.15.4 channel (11–26). 26 sits above most WiFi interference |
| `network_name` | `OpenThread-8f28` | Human-readable Thread network name |
| `pan_id` | `0x8f28` | 802.15.4 PAN ID |
| `ext_pan_id` | `0xd63e8e3e495ebbc3` | Extended PAN ID (8 bytes) |
| `pskc` | `0xc23a...2e27` | Pre-Shared Key for the Commissioner (16 bytes) |
| `mesh_local_prefix` | `fd53:145f:ed22:ad81::/64` | ULA prefix for on-mesh addresses |
| `network_key` | from `secrets.yaml` | Thread master key (16 bytes / 32 hex chars) |
| `force_dataset` | `true` | Overwrite the stored dataset on every boot |
| `backbone` | `ethernet` | Thread↔LAN bridge uses the wired interface |

> 🔐 **These values are examples committed to the repo.** Before using the device, change
> `network_name`, `pan_id`, `ext_pan_id`, `pskc`, `mesh_local_prefix` and especially
> `network_key` — anyone who knows them can join your Thread network.

`force_dataset: true` means the dataset in YAML always wins at boot. That is convenient while
experimenting, but it will also **reset any dataset you provision later** (e.g. via a commissioner).
Set it to `false` once your parameters are final.

`core_options` are compiled into the ESP-IDF OpenThread build:
`COAP_BLOCKWISE_TRANSFER_ENABLE` enables block-wise CoAP transfers (needed by some commissioning /
OTA-over-Thread flows), and the MAC retry option raises direct frame retries from the default to 5
for a more resilient link.

---

## 5. Build & flash

### 5.1 Required secrets

The config pulls two values from `secrets.yaml` (create it next to the YAML):

```yaml
# 32 hex characters (16 bytes) — used as the Thread network_key
# and also as the OTA password
zb_gw03__encryption_key: "0123456789abcdef0123456789abcdef"
```

Generate your own random value — do **not** reuse the example.

### 5.2 ESP32 firmware

```bash
# run from this directory
esphome run esphome_otbr.yaml
```

- Framework is **ESP-IDF** (`version: recommended`), so the first build takes noticeably longer
  than the Arduino-based Zigbee config.
- `ota: allow_partition_access: true` is set — required so OTA can touch the partition layout used
  by this build. OTA listens on port **3232**.

### 5.3 RCP firmware for the EFR32MG21

The Thread stack needs matching **RCP** firmware on the radio chip:

- Source:
  <https://github.com/xsp1989/zigbeeFirmware/tree/master/firmware/ZigbeeBridge_SM-011-signed/ot-rcp>
- Pick the image in the **`ot-rcp`** folder (SM-011 / EFR32MG21, Spinel over UART, **230400** baud).
  This is a different image from the EZSP firmware used in serial-server mode.
- Flashing options:
  1. **Vendor flashing tool** — some ZB-GW03 revisions ship a web UI or utility that flashes the EFR32 over the network.
  2. **Through the ESP32 passthrough** — turn on `Zigbee Download Mode` (GPIO12 low), reset the chip,
     then write the image with a serial tool such as `universal-silabs-flasher`.
  3. **Direct SWD/UART on the EFR32** — if you have physical access and a suitable probe.

When done, turn `Download Mode` off. On boot the config clears `download_mode` automatically
(`on_boot` priority 600), and the `openthread` component drives `reset_pin` (GPIO13) itself.

> ⚠️ If the RCP firmware is missing, mismatched, or the baud rate differs, the ESP32 will log
> Spinel/`rcp` errors and the Thread interface will never come up.

### 5.4 Network configuration

DHCP is used by default. For a fixed address add a `manual_ip` block:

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

> Note the syntax here differs from the Zigbee config: this file uses the nested
> `clk: { pin: GPIO17, mode: CLK_OUT }` form instead of `clk_mode: GPIO17_OUT`.
> Keep the form that matches your ESPHome version.

IPv6 must stay enabled (`network: enable_ipv6: true`) — Thread on-mesh prefixes are advertised
over IPv6, and the border router is useless without it.

---

## 6. Verifying the Thread network

1. **Boot log** — with `logger: level: VERY_VERBOSE` the ESP32 prints the OpenThread state.
   Look for the role transitioning to `leader` and the border router service starting.
2. **Interface state** — from the ESPHome log, the Thread interface should report `leader`
   (or `router` if another border router already leads the partition).
3. **Ping the mesh-local prefix** — from a LAN host with IPv6:
   ```bash
   ping6 fd53:145f:ed22:ad81::1     # adjust to your mesh_local_prefix
   ```
4. **Join a node** — commission a Thread device with the same dataset
   (network name, channel, PAN ID, network key, PSKc). Once joined, it receives an address
   under `mesh_local_prefix` and becomes reachable from the LAN.

`logger` runs at `VERY_VERBOSE` and `baud_rate: 921600` by default — fine for debugging,
but very chatty for long-term use. Lower it to `INFO` once things work.

---

## 7. Limitations

- ❌ **No OTBR REST API.** ESPHome's `openthread` component does not expose the REST endpoints
  (`/node`, `/dataset`, `/commissioner`, …) that Home Assistant's *OpenThread Border Router*
  integration talks to. The device therefore **cannot be added to HA as an OTBR**.
  This is a framework gap, not a configuration mistake.
- ❌ No Thread commissioning UI. You must join nodes with the dataset values yourself.
- ⚠️ **Experimental** — the configuration and the underlying ESPHome component are still evolving.
- ⚠️ Single radio, no Thread + Zigbee concurrency: the EFR32MG21 serves one protocol at a time,
  and the two modes need different firmware images.
- ⚠️ No Zigbee reset switch in this config — reset is owned by the `openthread` component.

---

## 8. ESPHome entities

| Entity | Type | Purpose |
| --- | --- | --- |
| `Restart` | switch | Reboot the ESP32 |
| `Zigbee Download Mode` | switch | Pulls GPIO12 low to put the EFR32 into its bootloader (RCP flashing) |
| `Zigbee Reset Button` | binary_sensor | On-board button; press = clear download mode |
| `green led` | light | Green indicator (dim / flash) |
| `status_led` | internal | System status indication |

API: port **6053**, encryption enabled. OTA: port **3232**, password from `secrets.yaml`.

---

## 9. Troubleshooting

**Q1: Thread never starts / `rcp` or Spinel errors in the log**
- RCP firmware missing or wrong image → flash `ot-rcp`, not the EZSP image
- Baud mismatch: `rcp.baud_rate` must be **230400**
- EFR32 stuck in bootloader → make sure `Zigbee Download Mode` is off, then power-cycle

**Q2: Device is up but no IPv6 / LAN hosts can't reach Thread nodes**
- `network: enable_ipv6: true` must be present
- Your router/switch must pass IPv6; some APs block multicast (needed for Thread's MLE/CoAP)
- Confirm the mesh-local prefix in YAML matches what you're pinging

**Q3: Nodes join but get no routable address**
- `force_dataset: true` wipes any dataset set later — set it to `false` after provisioning
- Verify the node used the exact same network key, PSKc, PAN ID and channel

**Q4: First build fails or times out**
- ESP-IDF builds are heavy; give the build machine time and disk space
- `esphome clean esphome_otbr.yaml` and retry

**Q5: Can I use WiFi instead of Ethernet?**
- Uncomment the `wifi:` block and remove `ethernet:` (LAN8720 occupies GPIO16/17/18/23).
  Keep `network: enable_ipv6: true`. Ethernet is strongly preferred for a border router.

**Q6: Why can't HA see it as a border router?**
- Expected — see section 7. There is no REST API in ESPHome's OpenThread support.

---

## 10. Repository layout

```
esphome-otbr/
├── README.md            # English (default, this file)
├── README.zh-CN.md      # 简体中文
├── README.txt           # Original short notes
└── esphome_otbr.yaml    # ESPHome configuration (OTBR mode)
```

---

## 11. References

- ESPHome OpenThread component: <https://esphome.io/components/openthread.html>
- OpenThread Border Router docs: <https://openthread.io/guides/border-router>
- RCP firmware (ZigbeeBridge_SM-011-signed / ot-rcp):
  <https://github.com/xsp1989/zigbeeFirmware/tree/master/firmware/ZigbeeBridge_SM-011-signed/ot-rcp>
- `esphome-stream-server` component (declared but unused in this config):
  <https://github.com/oxan/esphome-stream-server>
- Upstream reference project: `syssi/esphome-zb-gw03`

---

## 12. Notes

- The YAML contains a hard-coded **API encryption key**; `secrets.yaml` holds the OTA password
  and Thread network key. Replace everything before publishing this repo.
- The Thread dataset values (`pskc`, `ext_pan_id`, `mesh_local_prefix`, `pan_id`) are example
  values — treat them as compromised and generate new ones.
- The ESP32 is a border router: keep it on a trusted LAN, and do not expose its API/OTA ports
  to the internet.
