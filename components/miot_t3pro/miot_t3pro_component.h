#pragma once

#include "esphome/core/component.h"

namespace miot_t3pro {

extern "C" {
void miot_t3pro_core_init(void);
void miot_t3pro_core_poll(void);
void miot_t3pro_core_set_readings(float temp_c, float hum_pct, float co2_ppm);
void miot_t3pro_core_set_screen_on(bool on);
void miot_t3pro_core_set_battery(uint8_t batt);
void miot_t3pro_core_factory_reset(void);
void miot_t3pro_core_set_log(void (*fn)(int level, const char *tag, const char *msg));
void miot_t3pro_core_log_heap(const char *when);
}

class MiotT3Pro : public esphome::Component {
 public:
  void setup() override;
  void loop() override;
  float get_setup_priority() const override { return esphome::setup_priority::LATE; }

  void set_battery(uint8_t batt) { this->battery_ = batt; }

  /// 喂给米家侧当前读数（温 ℃ / 湿 % / CO₂ ppm），由 1s 界面 lambda 每秒调用
  void set_readings(float temp_c, float hum_pct, float co2_ppm) {
    miot_t3pro_core_set_readings(temp_c, hum_pct, co2_ppm);
  }

  /// 亮屏/熄屏切换：亮屏持续广播，熄屏只在读数变化后连播 + 60s 心跳
  void set_screen_on(bool on) { miot_t3pro_core_set_screen_on(on); }

  /// 清掉绑定身份并重启（米家里删掉设备后重新添加前用）
  void factory_reset();

 protected:
  uint8_t battery_{90};
};

}  // namespace miot_t3pro
