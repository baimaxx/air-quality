import esphome.codegen as cg
import esphome.config_validation as cv
from esphome import pins
from esphome.components import i2c
from esphome.const import CONF_ID, CONF_RESET_PIN

CODEOWNERS = ["@baimaxx"]
DEPENDENCIES = ["i2c"]

CONF_INT_GPIO = "int_gpio"

gt911_power_ns = cg.esphome_ns.namespace("gt911_power")
GT911Power = gt911_power_ns.class_("GT911Power", cg.Component, i2c.I2CDevice)

CONFIG_SCHEMA = (
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(GT911Power),
            cv.Required(CONF_INT_GPIO): cv.int_range(min=0, max=48),
            cv.Optional(CONF_RESET_PIN): pins.gpio_output_pin_schema,
        }
    )
    .extend(i2c.i2c_device_schema(0x5D))
    .extend(cv.COMPONENT_SCHEMA)
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await i2c.register_i2c_device(var, config)
    cg.add(var.set_int_gpio(config[CONF_INT_GPIO]))
    await cg.add_pin(var.set_reset_pin, config.get(CONF_RESET_PIN))