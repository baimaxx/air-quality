#pragma once

#ifdef USE_ESP32

#include "esphome/core/component.h"

#include "esp_pm.h"

namespace esphome::pm_hold {

// 配合 power_management（esp32_power_management）使用：
// 屏幕亮着时拿住 CPU 高频锁，esp_pm 把 CPU 顶到 max_frequency；
// 熄屏且 RGB 面板已销毁后释放锁，CPU 降到 min_frequency 并允许自动浅睡。
class PMHold : public Component {
 public:
  void setup() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::POWER; }

  void cpu_awake();
  void cpu_sleep();

 protected:
  esp_pm_lock_handle_t cpu_lock_{nullptr};
  bool held_{false};
};

}  // namespace esphome::pm_hold

#endif