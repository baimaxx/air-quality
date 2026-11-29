import esphome.codegen as cg
import esphome.config_validation as cv
from esphome import automation
from esphome.const import CONF_ID

CODEOWNERS = ["@baimaxx"]
DEPENDENCIES = ["esp32"]

CONF_TOUCH_INT_GPIO = "touch_int_gpio"
CONF_ON_WAKE = "on_wake"

pm_hold_ns = cg.esphome_ns.namespace("pm_hold")
PMHold = pm_hold_ns.class_("PMHold", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(PMHold),
        cv.Optional(CONF_TOUCH_INT_GPIO): cv.int_range(min=0, max=48),
        cv.Optional(CONF_ON_WAKE): automation.validate_automation(single=True),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    if CONF_TOUCH_INT_GPIO in config:
        cg.add(var.set_touch_int_gpio(config[CONF_TOUCH_INT_GPIO]))
    if CONF_ON_WAKE in config:
        await automation.build_automation(
            var.get_touch_wake_trigger(), [], config[CONF_ON_WAKE]
        )
