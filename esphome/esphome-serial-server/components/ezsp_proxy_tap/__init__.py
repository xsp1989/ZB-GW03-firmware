"""EZSP proxy tap: acknowledges ASH frames of the NCP on behalf of a remote client.

The C++ side is a serial_proxy::SerialProxyTap observer. It needs no configuration
besides the serial_proxy instance it observes, so the schema is deliberately tiny.
"""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import serial_proxy
from esphome.const import CONF_ID

DEPENDENCIES = ["serial_proxy"]
MULTI_CONF = False

CONF_SERIAL_PROXY_ID = "serial_proxy_id"

ezsp_proxy_tap_ns = cg.esphome_ns.namespace("ezsp_proxy_tap")
EzspProxyTap = ezsp_proxy_tap_ns.class_("EzspProxyTap", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(EzspProxyTap),
        cv.Required(CONF_SERIAL_PROXY_ID): cv.use_id(serial_proxy.SerialProxy),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    # Both defines gate the C++ side: USE_SERIAL_PROXY_TAP enables the observer
    # interface in serial_proxy.h, USE_EZSP_PROXY_TAP enables this component.
    cg.add_define("USE_SERIAL_PROXY_TAP")
    cg.add_define("USE_EZSP_PROXY_TAP")
    parent = await cg.get_variable(config[CONF_SERIAL_PROXY_ID])
    var = cg.new_Pvariable(config[CONF_ID], parent)
    await cg.register_component(var, config)
