import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID

CODEOWNERS = ["@baimaxx"]
DEPENDENCIES = ["esp32"]

pm_hold_ns = cg.esphome_ns.namespace("pm_hold")
PMHold = pm_hold_ns.class_("PMHold", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(PMHold),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)