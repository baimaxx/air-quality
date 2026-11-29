#include "pm_hold.h"

#ifdef USE_ESP32

#include "esphome/core/log.h"

namespace esphome::pm_hold {

static const char *const TAG = "pm_hold";
// INT 一直停在事件电平超过这个时间就认为信号异常（驱动读不到、脚被短路等），
// 关掉 GPIO 唤醒让浅睡能继续（不做轮询兜底：异常时靠运动唤醒点亮）
static constexpr uint32_t TOUCH_STUCK_MS = 2000;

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
  auto gpio = static_cast<gpio_num_t>(this->touch_int_gpio_);
  // gpio_wakeup_enable 会把该脚的触发类型改成电平，而 GT911 驱动还在这根脚上
  // 挂着中断服务：电平一旦持续（手势模式空闲 INT 就是低），ISR 会被无限重入，
  // 约 300ms 后触发 Interrupt WDT。浅睡唤醒只用 wakeup_enable + 电平类型，
  // 不依赖 CPU 中断，所以先关掉 CPU 侧中断，唤醒流程结束后再恢复边沿中断
  gpio_intr_disable(gpio);
  gpio_int_type_t level = this->touch_wake_high_ ? GPIO_INTR_HIGH_LEVEL : GPIO_INTR_LOW_LEVEL;
  this->touch_wake_armed_ = gpio_wakeup_enable(gpio, level) == ESP_OK;
  this->touch_wake_fired_ = false;
}

void PMHold::disarm_touch_wake_() {
  if (this->touch_int_gpio_ < 0 || !this->touch_wake_armed_)
    return;
  gpio_wakeup_disable(static_cast<gpio_num_t>(this->touch_int_gpio_));
  this->touch_wake_armed_ = false;
  // 这里不恢复 CPU 中断：芯片可能还在手势模式/复位过程中，等 restore_touch_irq()
}

void PMHold::restore_touch_irq() {
  if (this->touch_int_gpio_ < 0 || this->touch_wake_armed_)
    return;
  auto gpio = static_cast<gpio_num_t>(this->touch_int_gpio_);
  // GT911 驱动按 0x804D 选择下降沿（本板 Active Low）；调用方保证芯片已回 Normal
  gpio_set_intr_type(gpio, GPIO_INTR_NEGEDGE);
  gpio_intr_enable(gpio);
}

void PMHold::disable_touch_irq() {
  if (this->touch_int_gpio_ < 0 || this->touch_wake_armed_)
    return;
  gpio_intr_disable(static_cast<gpio_num_t>(this->touch_int_gpio_));
}

void PMHold::loop() {
  if (this->touch_int_gpio_ < 0 || this->held_ || !this->touch_wake_armed_)
    return;
  auto gpio = static_cast<gpio_num_t>(this->touch_int_gpio_);
  bool active = gpio_get_level(gpio) == (this->touch_wake_high_ ? 1 : 0);
  bool gpio_wake = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_GPIO;
  if (!gpio_wake)
    this->gpio_cause_handled_ = false;

  // 电平判定：INT 处于"有事件"电平（普通模式触摸为低、手势模式双击为高）
  // 时触发一次，脚本读掉状态后电平恢复；恢复前不重复触发
  if (active && !this->touch_wake_fired_) {
    this->touch_wake_fired_ = true;
    this->gpio_cause_handled_ = true;
    this->touch_low_since_ = millis();
    this->touch_wake_trigger_.trigger();
    return;
  }
  if (!active)
    this->touch_wake_fired_ = false;

  // 手势模式的 INT 是 ≥250µs 的高脉冲：CPU 从浅睡醒来时可能已回落到空闲
  // 低电平，只看电平会漏掉双击。本轮休眠由 GPIO 唤醒（本组件只注册了这一
  // 路）就补查一次手势寄存器；pending 电平在下一轮会由 touch_check 读掉
  if (gpio_wake && !this->gpio_cause_handled_) {
    this->gpio_cause_handled_ = true;
    this->touch_wake_fired_ = true;
    this->touch_low_since_ = millis();
    ESP_LOGI(TAG, "gpio wake with INT already idle, check gesture register");
    this->touch_wake_trigger_.trigger();
    return;
  }

  if (active && this->touch_wake_fired_ && millis() - this->touch_low_since_ > TOUCH_STUCK_MS) {
    ESP_LOGW(TAG, "touch INT stuck at wake level, gpio wake disabled until next sleep");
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