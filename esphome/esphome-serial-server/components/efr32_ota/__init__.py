"""efr32_ota — upgrade the EFR32MG21 Zigbee NCP over the ESPHome web server.

Endpoints registered on the existing web server (behind the same auth and
same-origin guard as the built-in UI):

    GET  /api/efr32/info          module info
    GET  /api/efr32/ota/status    upgrade status (JSON, polled by addons.js)
    POST /api/efr32/ota           multipart/form-data firmware upload

The ESP32's own OTA (/update) is untouched.
"""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import switch, uart
from esphome.const import CONF_ID

DEPENDENCIES = ["uart", "web_server_base", "switch"]
# serial_proxy is registered under the upstream component name and namespace (see its
# __init__.py), so it can still be referenced as serial_proxy here.
AUTO_LOAD = ["serial_proxy"]
MULTI_CONF = False

CONF_UART_ID = "uart_id"
CONF_RESET_SWITCH = "reset_switch"
CONF_BOOTLOADER_SWITCH = "bootloader_switch"
CONF_SERIAL_PROXY_ID = "serial_proxy_id"
CONF_UART_TCP_ID = "uart_tcp_id"
CONF_URL = "url"
CONF_VERBOSE = "verbose"
CONF_MAX_UPLOAD_SIZE = "max_upload_size"
CONF_BOOTLOADER_DELAY = "bootloader_delay"
CONF_RESET_DELAY = "reset_delay"

efr32_ota_ns = cg.esphome_ns.namespace("efr32_ota")
Efr32Ota = efr32_ota_ns.class_("Efr32Ota", cg.Component)
# The maintained serial proxy (components/serial_proxy, registered under the upstream
# serial_proxy name).
SerialProxy = cg.esphome_ns.namespace("serial_proxy").class_("SerialProxy", cg.Component)
# Local uart_tcp (components/uart_tcp). acquire()/release() pause TCP forwarding during
# an upgrade.
UartTcp = cg.esphome_ns.namespace("uart_tcp").class_("UartTcp", cg.Component)

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(Efr32Ota),
            cv.Required(CONF_UART_ID): cv.use_id(uart.UARTComponent),
            # Reuse the existing GPIO switches: defining the pins again would trip
            # ESPHome's "Pin used in multiple places" check.
            cv.Required(CONF_RESET_SWITCH): cv.use_id(switch.Switch),
            cv.Required(CONF_BOOTLOADER_SWITCH): cv.use_id(switch.Switch),
            # Optional: the serial_proxy that also reads this UART. Given one, the
            # component takes the port away from it while the upgrade runs -- a
            # subscribed serial_proxy reads the bootloader's ACK/NAK before the XMODEM
            # sender does, and the NCP then retransmits blocks the sender has already
            # moved past.
            cv.Optional(CONF_SERIAL_PROXY_ID): cv.use_id(SerialProxy),
            # Optional: the TCP bridge that also uses this UART (z2m's tcp:// port).
            # It is suspended for the duration of the upgrade so its reader cannot
            # steal the bootloader's ACK/NAK and its client cannot inject bytes.
            cv.Optional(CONF_UART_TCP_ID): cv.use_id(UartTcp),
            cv.Optional(CONF_URL, default="/api/efr32/ota"): cv.string_strict,
            cv.Optional(CONF_VERBOSE, default=False): cv.boolean,
            cv.Optional(CONF_MAX_UPLOAD_SIZE, default="1536kB"): cv.validate_bytes,
            cv.Optional(CONF_BOOTLOADER_DELAY, default="100ms"): cv.positive_time_period_milliseconds,
            cv.Optional(CONF_RESET_DELAY, default="300ms"): cv.positive_time_period_milliseconds,
        }
    ).extend(cv.COMPONENT_SCHEMA),
    cv.only_on_esp32,
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)

    uart_var = await cg.get_variable(config[CONF_UART_ID])
    cg.add(var.set_uart(uart_var))

    reset_sw = await cg.get_variable(config[CONF_RESET_SWITCH])
    cg.add(var.set_reset_switch(reset_sw))

    boot_sw = await cg.get_variable(config[CONF_BOOTLOADER_SWITCH])
    cg.add(var.set_bootloader_switch(boot_sw))

    if CONF_SERIAL_PROXY_ID in config:
        proxy = await cg.get_variable(config[CONF_SERIAL_PROXY_ID])
        cg.add(var.set_serial_proxy(proxy))

    if CONF_UART_TCP_ID in config:
        bridge = await cg.get_variable(config[CONF_UART_TCP_ID])
        cg.add(var.set_uart_tcp(bridge))

    cg.add(var.set_url(config[CONF_URL]))
    cg.add(var.set_verbose(config[CONF_VERBOSE]))
    cg.add(var.set_max_upload_size(config[CONF_MAX_UPLOAD_SIZE]))
    cg.add(var.set_bootloader_delay(config[CONF_BOOTLOADER_DELAY]))
    cg.add(var.set_reset_delay(config[CONF_RESET_DELAY]))
