#include "miot_t3pro_component.h"

#include "esphome/core/application.h"
#include "esphome/core/log.h"

namespace miot_t3pro {

static const char *const TAG = "miot_t3pro";

static void core_log_bridge(int level, const char *tag, const char *msg) {
  if (level <= 0) {
    ESP_LOGE(tag, "%s", msg);
  } else if (level == 1) {
    ESP_LOGW(tag, "%s", msg);
  } else {
    ESP_LOGI(tag, "%s", msg);
  }
}

void MiotT3Pro::setup() {
  miot_t3pro_core_set_log(core_log_bridge);
  miot_t3pro_core_set_battery(this->battery_);
  miot_t3pro_core_init();
}

void MiotT3Pro::loop() { miot_t3pro_core_poll(); }

void MiotT3Pro::factory_reset() {
  ESP_LOGW(TAG, "clearing Mi Home bind identity and rebooting");
  miot_t3pro_core_factory_reset();
  esphome::App.safe_reboot();
}

}  // namespace miot_t3pro
