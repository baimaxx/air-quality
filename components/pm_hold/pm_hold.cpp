#include "pm_hold.h"

#ifdef USE_ESP32

#include "esphome/core/log.h"

namespace esphome::pm_hold {

static const char *const TAG = "pm_hold";

void PMHold::setup() {
  esp_err_t err = esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "ui_awake", &this->cpu_lock_);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "pm lock create failed: %s", esp_err_to_name(err));
    this->cpu_lock_ = nullptr;
    return;
  }
  // 开机即亮屏，先拿住高频锁
  this->cpu_awake();
}

void PMHold::dump_config() {
  ESP_LOGCONFIG(TAG, "PM hold: %s", this->cpu_lock_ != nullptr ? "ready" : "unavailable");
}

void PMHold::cpu_awake() {
  if (this->cpu_lock_ != nullptr && !this->held_) {
    esp_pm_lock_acquire(this->cpu_lock_);
    this->held_ = true;
  }
}

void PMHold::cpu_sleep() {
  if (this->cpu_lock_ != nullptr && this->held_) {
    esp_pm_lock_release(this->cpu_lock_);
    this->held_ = false;
  }
}

}  // namespace esphome::pm_hold

#endif