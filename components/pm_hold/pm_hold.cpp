#include "pm_hold.h"

#ifdef USE_ESP32

#include "esphome/core/log.h"
#include "esphome/core/wake.h"
#include "driver/usb_serial_jtag.h"

namespace esphome::pm_hold {

static const char *const TAG = "pm_hold";
// INT 一直停在事件电平超过这个时间就认为信号异常（驱动读不到、脚被短路等），
// 关掉 GPIO 唤醒让浅睡能继续（不做轮询兜底：异常时靠触摸重新点按/重启恢复）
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
#if defined(CONFIG_PM_LIGHT_SLEEP_CALLBACKS)
  // 熄屏静默时主循环的 loop_interval 是分钟级，主任务阻塞在长超时里；
  // 触摸把芯片从浅睡叫醒后不会自动解开那个等待，需要退出回调把它叫醒去跑 touch_check
  esp_pm_sleep_cbs_register_config_t cbs = {};
  cbs.exit_cb = on_light_sleep_exit_;
  cbs.exit_cb_user_arg = this;
  esp_err_t cb_err = esp_pm_light_sleep_register_cbs(&cbs);
  if (cb_err != ESP_OK) {
    ESP_LOGE(TAG, "light sleep exit callback register failed: %s", esp_err_to_name(cb_err));
  }
#endif
}

#if defined(CONFIG_PM_LIGHT_SLEEP_CALLBACKS)
esp_err_t PMHold::on_light_sleep_exit_(int64_t sleep_time_us, void *arg) {
  (void) sleep_time_us;
  auto *self = static_cast<PMHold *>(arg);
  if (self->touch_wake_armed_ && esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_GPIO) {
    esphome::wake_loop_any_context();
  }
  return ESP_OK;
}
#endif

void PMHold::arm_touch_wake_() {
  if (this->touch_int_gpio_ < 0 || this->touch_wake_armed_)
    return;
  auto gpio = static_cast<gpio_num_t>(this->touch_int_gpio_);
  // gpio_wakeup_enable 会把该脚的触发类型改成电平，而 GT911 驱动还在这根脚上
  // 挂着中断服务：触摸时 INT 拉低并保持到状态被读走，ISR 会被无限重入，
  // 约 300ms 后触发 Interrupt WDT。浅睡唤醒只用 wakeup_enable + 电平类型，
  // 不依赖 CPU 中断，所以先关掉 CPU 侧中断，唤醒流程结束后再恢复边沿中断
  gpio_intr_disable(gpio);
  this->touch_wake_armed_ = gpio_wakeup_enable(gpio, GPIO_INTR_LOW_LEVEL) == ESP_OK;
  this->touch_wake_fired_ = false;
}

void PMHold::disarm_touch_wake_() {
  if (this->touch_int_gpio_ < 0 || !this->touch_wake_armed_)
    return;
  gpio_wakeup_disable(static_cast<gpio_num_t>(this->touch_int_gpio_));
  this->touch_wake_armed_ = false;
  // 这里不恢复 CPU 中断：INT 可能还停在事件电平，等 restore_touch_irq()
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
  // 不要求 !held_：USB 连着时 CPU 醒着但唤醒检测照常武装，靠轮询电平也能
  // 触发触摸唤醒（否则 USB 下点按无法验证）
  if (this->touch_int_gpio_ < 0 || !this->touch_wake_armed_)
    return;
  auto gpio = static_cast<gpio_num_t>(this->touch_int_gpio_);
  bool active = gpio_get_level(gpio) == 0;
  bool gpio_wake = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_GPIO;
  if (!gpio_wake)
    this->gpio_cause_handled_ = false;

  // 电平判定：INT 处于"有事件"电平（触摸为低）时触发一次，
  // 脚本读掉状态后电平恢复；恢复前不重复触发
  if (active && !this->touch_wake_fired_) {
    this->touch_wake_fired_ = true;
    this->gpio_cause_handled_ = true;
    this->touch_low_since_ = millis();
    this->touch_wake_trigger_.trigger();
    return;
  }
  if (!active)
    this->touch_wake_fired_ = false;

  // CPU 从浅睡醒来时 INT 可能已回到空闲高电平（触摸很短或判定有延迟），
  // 只看电平会漏掉。本轮休眠由 GPIO 唤醒（本组件只注册了这一路）
  // 就补查一次触摸状态；pending 数据由 touch_check 读掉
  if (gpio_wake && !this->gpio_cause_handled_) {
    this->gpio_cause_handled_ = true;
    this->touch_wake_fired_ = true;
    this->touch_low_since_ = millis();
    ESP_LOGI(TAG, "gpio wake with INT already idle, check touch status");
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
  // USB 连着不进浅睡：S3 的 USB-Serial/JTAG 浅睡后假死（端口在但收不到数据，
  // esptool 连不上，只能按 reset/拔插）。插线意味着开发或充电，不差这点电；
  // 电池上没有 USB，省电行为不变
  if (usb_serial_jtag_is_connected()) {
    ESP_LOGI(TAG, "usb attached, skip light sleep (arm wake only)");
    this->arm_touch_wake_();
    return;
  }
  if (this->cpu_lock_ != nullptr && this->held_) {
    esp_pm_lock_release(this->cpu_lock_);
    this->held_ = false;
  }
  this->arm_touch_wake_();
}

}  // namespace esphome::pm_hold

#endif