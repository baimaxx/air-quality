#pragma once

#ifdef USE_ESP32

#include "esphome/core/component.h"
#include "esphome/core/automation.h"
#include "esphome/core/hal.h"

#include "esp_pm.h"
#include "driver/gpio.h"
#include "esp_sleep.h"
#include "driver/usb_serial_jtag.h"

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
  Trigger<> *get_touch_wake_trigger() { return &this->touch_wake_trigger_; }

  void cpu_awake();
  void cpu_sleep();
  // 射频占空比调度用：USB 连着（开发场景）保持射频常开
  bool is_usb_attached() { return usb_serial_jtag_is_connected(); }
  // 唤醒流程把 GT911 恢复成 Normal 模式后调用：恢复触摸驱动的下降沿中断。
  // 浅睡期间该脚中断是关闭的（电平唤醒会改触发类型，开着会中断风暴）
  void restore_touch_irq();
  // 入睡流程一开始就调用：熄屏到真正入睡之间芯片可能切模式触发 INT 边沿，
  // 关掉 CPU 中断可避免驱动收到"假触摸"
  void disable_touch_irq();

 protected:
  void arm_touch_wake_();
  void disarm_touch_wake_();
#if defined(CONFIG_PM_LIGHT_SLEEP_CALLBACKS)
  static esp_err_t on_light_sleep_exit_(int64_t sleep_time_us, void *arg);
#endif

  esp_pm_lock_handle_t cpu_lock_{nullptr};
  bool held_{false};
  int touch_int_gpio_{-1};
  bool touch_wake_armed_{false};
  bool touch_wake_fired_{false};
  bool gpio_cause_handled_{false};
  uint32_t touch_low_since_{0};
  Trigger<> touch_wake_trigger_;
};

}  // namespace esphome::pm_hold

#endif