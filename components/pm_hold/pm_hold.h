#pragma once

#ifdef USE_ESP32

#include "esphome/core/component.h"
#include "esphome/core/automation.h"
#include "esphome/core/hal.h"

#include "esp_pm.h"
#include "driver/gpio.h"
#include "esp_sleep.h"

namespace esphome::pm_hold {

// 配合 power_management（esp32_power_management）使用：
// 屏幕亮着时拿住 CPU 高频锁，esp_pm 把 CPU 顶到 max_frequency；
// 熄屏且 RGB 面板已销毁后释放锁，CPU 降到 min_frequency 并允许自动浅睡。
// 另外负责浅睡期间的触摸唤醒：GT911 的 INT 脚在触摸时保持低电平，
// 用 GPIO 电平唤醒（gpio_wakeup_enable 会自动让该脚不参与
// PM_SLP_DISABLE_GPIO 的整体隔离）。
class PMHold : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::POWER; }

  // 号码必须与 touchscreen.gt911 的 interrupt_pin 一致；这里不声明成
  // ESPHome 引脚，避免同一个脚被两个引脚实例重复配置
  void set_touch_int_gpio(int gpio) { this->touch_int_gpio_ = gpio; }
  // GT911 正常模式空闲 INT 为高、触摸拉低；Gesture 模式空闲为低、双击拉高。
  // 熄屏前切到手势模式时置 true，否则保持 false
  void set_touch_wake_high(bool high) { this->touch_wake_high_ = high; }
  Trigger<> *get_touch_wake_trigger() { return &this->touch_wake_trigger_; }

  void cpu_awake();
  void cpu_sleep();

 protected:
  void arm_touch_wake_();
  void disarm_touch_wake_();

  esp_pm_lock_handle_t cpu_lock_{nullptr};
  bool held_{false};
  int touch_int_gpio_{-1};
  bool touch_wake_high_{false};
  bool touch_wake_armed_{false};
  bool touch_wake_fired_{false};
  uint32_t touch_low_since_{0};
  Trigger<> touch_wake_trigger_;
};

}  // namespace esphome::pm_hold

#endif