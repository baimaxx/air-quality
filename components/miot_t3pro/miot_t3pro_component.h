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
void miot_t3pro_core_set_usb_connected(bool on);
void miot_t3pro_core_log_heap(const char *when);
int miot_t3pro_core_loop_mode(void);
}

class MiotT3Pro : public esphome::Component {
 public:
  void setup() override;
  void loop() override;
  float get_setup_priority() const override { return esphome::setup_priority::LATE; }

  /// 喂给米家侧当前电量百分比（吸附电池电压换算），运行时由刷新脚本调用
  void set_battery(uint8_t batt) {
    this->battery_ = batt;
    miot_t3pro_core_set_battery(batt);
  }

  /// 喂给米家侧当前读数（温 ℃ / 湿 % / CO₂ ppm），由界面刷新脚本在读数更新时调用
  void set_readings(float temp_c, float hum_pct, float co2_ppm) {
    miot_t3pro_core_set_readings(temp_c, hum_pct, co2_ppm);
    this->sync_loop_cadence_();
  }

  /// 亮屏/熄屏切换：亮屏持续广播，熄屏只在每轮传感器读数更新后连播
  void set_screen_on(bool on) {
    miot_t3pro_core_set_screen_on(on);
    this->sync_loop_cadence_();
  }

  /// 联网对时/维护期间临时把主循环节拍提到 100ms，让 WiFi 连接状态机正常推进
  void set_net_busy(bool busy) {
    this->net_busy_ = busy;
    this->sync_loop_cadence_();
  }

  /// 清掉绑定身份并重启（米家里删掉设备后重新添加前用）
  void factory_reset();

 protected:
  /// 按 BLE 状态（和 USB 是否连着）调整主循环节拍：熄屏静默时拉长到分钟级，
  /// 亮屏/连接/广播窗口保持 16ms（UI 与 GATT 会话交互）
  void sync_loop_cadence_();

  uint8_t battery_{90};
  bool net_busy_{false};
};

}  // namespace miot_t3pro
