#pragma once

#ifdef USE_ESP32

#include "esphome/core/component.h"
#include "esphome/core/gpio.h"
#include "esphome/components/i2c/i2c.h"

namespace esphome::gt911_power {

// 熄屏省电：把 GT911 切到 Gesture 模式（双击时 INT 出高电平唤醒 Host）。
// Gesture 模式的扫描比 Normal/Green 省得多，代价是普通点按不再产生触摸数据，
// 只能双击唤醒（已确认可接受）。进模式前把双击开关写进芯片的运行时配置
// （只改 RAM，不写 NVM：NVM 一旦写坏，芯片会带着 0 分辨率启动，触摸坐标
// 全乱）。配置每次入睡幂等重写；唤醒时优先命令 0 回 Normal、不复位芯片
// （复位会重载 NVM，实测复位后配置区长时间读不出，手势模式随之不可用）。
//
// 与 ESPHome 内置 gt911 驱动共存：INT(GPIO) 在 reset 期间由本组件临时驱动为
// 输出低电平（GT911 靠这个选 0x5D 地址），reset 完成后交回输入；驱动的
// 中断服务和校准状态不受影响。
class GT911Power : public Component, public i2c::I2CDevice {
 public:
  void dump_config() override;

  void set_int_gpio(int gpio) { this->int_gpio_ = gpio; }
  void set_reset_pin(GPIOPin *pin) { this->reset_pin_ = pin; }

  // 返回 true 表示芯片确认已进入手势模式（0x8140 读回 ASCII "GEST"），
  // false 时上层应回退到普通模式唤醒（INT 低电平触摸唤醒）
  bool enter_gesture();
  // 返回 true 表示已回到 Normal 模式（0x8140 读回产品 ID "911"）；
  // 优先命令 0 退出（不复位芯片），失败才复位兜底；
  // false 时上层应保持熄屏，不要恢复触摸中断
  bool exit_gesture();

 protected:
  bool read_reg_(uint16_t reg, uint8_t *data, size_t len);
  bool write_reg_(uint16_t reg, uint8_t value);
  bool read_config_(uint8_t *buf);
  bool write_config_(uint8_t *buf);
  bool reset_chip_();
  // 产品 ID 0x8140 == "911" 才算 Normal；全 0（初始化未完成）不算
  bool is_normal_();
  // 1 = Gesture（0x8140 为 "GEST"），0 = Normal（产品 ID），-1 = I2C 读失败
  int read_mode_();

  int int_gpio_{-1};
  GPIOPin *reset_pin_{nullptr};
  bool gesture_sent_{false};
  bool in_gesture_{false};
};

}  // namespace esphome::gt911_power

#endif