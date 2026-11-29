#include "pm_hold.h"

#ifdef USE_ESP32

#include "esphome/core/log.h"

namespace esphome::pm_hold {

static const char *const TAG = "pm_hold";
// INT 一直拉低超过这个时间就认为信号异常（驱动读不到、脚被短路等），
// 关掉 GPIO 唤醒让浅睡能继续，触摸改由 1 秒兜底轮询接管
static constexpr uint32_t TOUCH_STUCK_LOW_MS = 2000;

void PMHold::setup() {
  esp_err_t err = esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "ui_awake", &this->cpu_lock_);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "pm lock create failed: %s", esp_err_to_name(err));
    this->cpu_lock_ = nullptr;
  } else {
    // 开机即亮屏，先拿住高频锁
    this->cpu_awake();
  }
  if (this->touch_int_gpio_ >= 0) {
    // gpio_wakeup_enable/disable 内部会解除/恢复 PM_SLP_DISABLE_GPIO 对该脚的
    // 隔离，其余脚照常隔离，那 200~300µA 的省电不受影响
    esp_sleep_enable_gpio_wakeup();
    ESP_LOGI(TAG, "touch wake on GPIO%d enabled (light sleep)", this->touch_int_gpio_);
  }
}

void PMHold::arm_touch_wake_() {
  if (this->touch_int_gpio_ < 0 || this->touch_wake_armed_)
    return;
  this->touch_wake_armed_ =
      gpio_wakeup_enable(static_cast<gpio_num_t>(this->touch_int_gpio_), GPIO_INTR_LOW_LEVEL) == ESP_OK;
  this->touch_wake_fired_ = false;
}

void PMHold::disarm_touch_wake_() {
  if (this->touch_int_gpio_ < 0 || !this->touch_wake_armed_)
    return;
  gpio_wakeup_disable(static_cast<gpio_num_t>(this->touch_int_gpio_));
  this->touch_wake_armed_ = false;
}

void PMHold::loop() {
  if (this->touch_int_gpio_ < 0 || this->held_ || !this->touch_wake_armed_)
    return;
  // 电平判定而不是查唤醒原因：INT 低 = 有未读触摸，触发后由脚本读 0x814E
  // 清掉；INT 回高前不重复触发，回高后自然恢复，不依赖唤醒原因寄存器的时序
  bool low = gpio_get_level(static_cast<gpio_num_t>(this->touch_int_gpio_)) == 0;
  if (!low) {
    this->touch_wake_fired_ = false;
    return;
  }
  if (!this->touch_wake_fired_) {
    this->touch_wake_fired_ = true;
    this->touch_low_since_ = millis();
    this->touch_wake_trigger_.trigger();
    return;
  }
  if (millis() - this->touch_low_since_ > TOUCH_STUCK_LOW_MS) {
    ESP_LOGW(TAG, "touch INT stuck low, gpio wake disabled until next sleep");
    this->disarm_touch_wake_();
  }
}

void PMHold::dump_config() {
  ESP_LOGCONFIG(TAG, "PM hold: %s", this->cpu_lock_ != nullptr ? "ready" : "unavailable");
  if (this->touch_int_gpio_ >= 0) {
    ESP_LOGCONFIG(TAG, "  touch wake gpio: %d", this->touch_int_gpio_);
  }
}

void PMHold::cpu_awake() {
  if (this->cpu_lock_ != nullptr && !this->held_) {
    esp_pm_lock_acquire(this->cpu_lock_);
    this->held_ = true;
  }
  this->disarm_touch_wake_();
}

void PMHold::cpu_sleep() {
  if (this->cpu_lock_ != nullptr && this->held_) {
    esp_pm_lock_release(this->cpu_lock_);
    this->held_ = false;
  }
  this->arm_touch_wake_();
}

}  // namespace esphome::pm_hold

#endif