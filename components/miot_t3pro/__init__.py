import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components.esp32 import (
    add_idf_sdkconfig_option,
    request_bluetooth,
    request_software_coexistence,
)
from esphome.const import CONF_ID

CODEOWNERS = ["@baimaxx"]
DEPENDENCIES = ["esp32"]

CONF_BATTERY = "battery"

miot_t3pro_ns = cg.esphome_ns.namespace("miot_t3pro")
MiotT3Pro = miot_t3pro_ns.class_("MiotT3Pro", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(MiotT3Pro),
        # 电量读数在电池第一次采样前先用这个值占位，之后由刷新脚本按电压换算更新
        cv.Optional(CONF_BATTERY, default=90): cv.int_range(min=0, max=100),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_battery(config[CONF_BATTERY]))

    # 蓝牙控制器 + NimBLE 主机（miot-ble-sdk 走 IDF NimBLE 的 C API，不是 Bluedroid）
    request_bluetooth()
    request_software_coexistence()
    add_idf_sdkconfig_option("CONFIG_BT_NIMBLE_ENABLED", True)
    add_idf_sdkconfig_option("CONFIG_BT_NIMBLE_ROLE_PERIPHERAL", True)
    add_idf_sdkconfig_option("CONFIG_BT_NIMBLE_ROLE_BROADCASTER", True)
    add_idf_sdkconfig_option("CONFIG_BT_NIMBLE_ROLE_CENTRAL", False)
    add_idf_sdkconfig_option("CONFIG_BT_NIMBLE_ROLE_OBSERVER", False)
    add_idf_sdkconfig_option("CONFIG_BT_NIMBLE_MAX_CONNECTIONS", 1)
    # spec 请求在 NimBLE host 任务里解析/应答（GET 8 属性、版本交换）：默认 4KB 会栈溢出
    # 触发 PANIC 重启（SDK 各真机对齐示例统一用 8192）
    add_idf_sdkconfig_option("CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE", 8192)
    add_idf_sdkconfig_option("CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU", 256)
    add_idf_sdkconfig_option("CONFIG_BT_NIMBLE_EXT_ADV", False)
    # 控制器活动实例：只用到 1 条广播 + 1 条连接（默认 6 个，每个 828B）
    add_idf_sdkconfig_option("CONFIG_BT_CTRL_BLE_MAX_ACT", 3)
    # 低功耗时钟用主晶振：BLE 可与 DFS / light sleep 共存（IDF power_save 示例 40m.esp32s3）
    add_idf_sdkconfig_option("CONFIG_BT_CTRL_MODEM_SLEEP", True)
    add_idf_sdkconfig_option("CONFIG_BT_CTRL_MODEM_SLEEP_MODE_1", True)
    add_idf_sdkconfig_option("CONFIG_BT_CTRL_LPCLK_SEL_MAIN_XTAL", True)
    add_idf_sdkconfig_option("CONFIG_BT_CTRL_MAIN_XTAL_PU_DURING_LIGHT_SLEEP", True)
    # mbedTLS：ECDH P-256 + AES-CCM（ESPHome 默认会把 CCM 等 TLS 附加项裁掉）
    add_idf_sdkconfig_option("CONFIG_MBEDTLS_ECP_C", True)
    add_idf_sdkconfig_option("CONFIG_MBEDTLS_ECDH_C", True)
    add_idf_sdkconfig_option("CONFIG_MBEDTLS_ECDSA_C", True)
    add_idf_sdkconfig_option("CONFIG_MBEDTLS_ECP_DP_SECP256R1_ENABLED", True)
    add_idf_sdkconfig_option("CONFIG_MBEDTLS_CCM_C", True)
