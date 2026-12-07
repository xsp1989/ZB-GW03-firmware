"""serial_proxy -- maintained fork of ESPHome's built-in serial_proxy.

The exposed API protocol matches the built-in component (same messages, same instance
index semantics and same result codes), so serialx / aioesphomeapi need no changes. The
differences are only in the C++ implementation:

  * acquire()/release() provide exclusive access for a firmware upgrade component on the
    same UART;
  * when the TX buffer is full it first waits for room, and only then drops bytes **with
    an explicit error** instead of silently truncating.

The directory and component name must stay ``serial_proxy``: ESPHome's API layer,
Application and entity_includes.h hard-code esphome::serial_proxy::SerialProxy upstream,
while local external components are mapped by their directory name to
esphome.components.<directory name> by the import hook. Directory name, namespace and
class name therefore all have to match upstream; only the implementation files differ.
"""

from dataclasses import dataclass

from esphome import pins
import esphome.codegen as cg
from esphome.components import uart
from esphome.components.const import CONF_DTR_PIN, CONF_RTS_PIN
from esphome.components.usb_uart import is_usb_uart_channel
import esphome.config_validation as cv
from esphome.const import CONF_NAME, CONF_UART_ID
from esphome.core import CORE, coroutine_with_priority
from esphome.coroutine import CoroPriority
import esphome.final_validate as fv
from esphome.types import ConfigType

CODEOWNERS = ["@renzhe"]
DEPENDENCIES = ["api", "uart"]

MULTI_CONF = True

serial_proxy_ns = cg.esphome_ns.namespace("serial_proxy")
SerialProxy = serial_proxy_ns.class_("SerialProxy", cg.Component, uart.UARTDevice)
SerialProxyTap = serial_proxy_ns.class_("SerialProxyTap")

api_enums_ns = cg.esphome_ns.namespace("api").namespace("enums")
SerialProxyPortType = api_enums_ns.enum("SerialProxyPortType")
SERIAL_PROXY_PORT_TYPES = SerialProxyPortType.options(
    "TTL", "RS232", "RS485", "USB_SERIAL", prefix="SERIAL_PROXY_PORT_TYPE_"
)

CONF_PORT_TYPE = "port_type"

DOMAIN = "serial_proxy"


@dataclass
class SerialProxyData:
    count: int = 0


def _get_data() -> SerialProxyData:
    if DOMAIN not in CORE.data:
        CORE.data[DOMAIN] = SerialProxyData()
    return CORE.data[DOMAIN]


CONFIG_SCHEMA = (
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(SerialProxy),
            cv.Required(CONF_NAME): cv.string_strict,
            cv.Required(CONF_PORT_TYPE): cv.enum(SERIAL_PROXY_PORT_TYPES, upper=True),
            cv.Optional(CONF_RTS_PIN): pins.gpio_output_pin_schema,
            cv.Optional(CONF_DTR_PIN): pins.gpio_output_pin_schema,
        }
    )
    .extend(cv.COMPONENT_SCHEMA)
    .extend(uart.UART_DEVICE_SCHEMA)
)


def _final_validate(config: ConfigType) -> ConfigType:
    is_usb = is_usb_uart_channel(config[CONF_UART_ID], fv.full_config.get())
    if config[CONF_PORT_TYPE] == "USB_SERIAL" and not is_usb:
        raise cv.Invalid(
            f"{CONF_PORT_TYPE} USB_SERIAL requires {CONF_UART_ID} to be a usb_uart channel"
        )
    return config


FINAL_VALIDATE_SCHEMA = _final_validate


@coroutine_with_priority(CoroPriority.FINAL)
async def _add_serial_proxy_count_define() -> None:
    """Emit the SERIAL_PROXY_COUNT define once with the final instance count."""
    count = _get_data().count
    if count > 0:
        cg.add_define("SERIAL_PROXY_COUNT", count)


async def to_code(config: ConfigType) -> None:
    var = await uart.new_uart_component(config)
    cg.add(cg.App.register_serial_proxy(var))
    cg.add(var.set_name(config[CONF_NAME]))
    cg.add(var.set_port_type(config[CONF_PORT_TYPE]))

    # port_type describes the electrical interface; a USB-to-RS485 adapter also reports
    # RS485. The USB identity itself comes from usb_uart.
    if is_usb_uart_channel(config[CONF_UART_ID], CORE.config):
        await cg.add_variable(var.set_usb_channel, config[CONF_UART_ID])
        cg.add_define("USE_SERIAL_PROXY_USB_IDENTITY")
    if uart.is_host_uart(config[CONF_UART_ID], CORE.config):
        await cg.add_variable(var.set_host_uart, config[CONF_UART_ID])
        cg.add_define("USE_SERIAL_PROXY_HOST_UART")

    # Upstream's API layer and Application both use these two macros to select the
    # SerialProxy code paths. USE_SERIAL_PROXY_TAP enables the tap observer interface
    # (ezsp_proxy_tap depends on it).
    cg.add_define("USE_SERIAL_PROXY")
    cg.add_define("USE_SERIAL_PROXY_TAP")

    # Track instance count for the FINAL priority define
    data = _get_data()
    if data.count == 0:
        CORE.add_job(_add_serial_proxy_count_define)
    data.count += 1

    await cg.add_pin(var.set_rts_pin, config.get(CONF_RTS_PIN))
    await cg.add_pin(var.set_dtr_pin, config.get(CONF_DTR_PIN))
