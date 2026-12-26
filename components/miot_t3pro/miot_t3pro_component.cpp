#include "miot_t3pro_component.h"

#include "esphome/core/application.h"
#include "esphome/core/log.h"

#include "driver/usb_serial_jtag.h"

namespace miot_t3pro {

static const char *const TAG = "miot_t3pro";

// 主循环节拍三档：交互 16ms（界面渲染 / GATT 会话）；仅广播轮换 100ms
// （熄屏连播窗口，广播帧 1.5s 轮换一次，够用又不用一直高频醒着）；
// 静默 60s（实际睡眠切块由 ESPHome 按看门狗上限截成 24s 一拍）
static constexpr uint32_t LOOP_FAST_MS = 16;
static constexpr uint32_t LOOP_ADV_MS = 100;
static constexpr uint32_t LOOP_IDLE_MS = 60000;

static void core_log_bridge(int level, const char *tag, const char *msg) {
  if (level <= 0) {
    ESP_LOGE(tag, "%s", msg);
  } else if (level == 1) {
    ESP_LOGW(tag, "%s", msg);
  } else {
    ESP_LOGI(tag, "%s", msg);
  }
}

void MiotT3Pro::setup() {
  miot_t3pro_core_set_log(core_log_bridge);
  miot_t3pro_core_set_battery(this->battery_);
  miot_t3pro_core_init();
}

void MiotT3Pro::loop() {
  miot_t3pro_core_set_usb_connected(usb_serial_jtag_is_connected());
  miot_t3pro_core_poll();
  this->sync_loop_cadence_();
}

void MiotT3Pro::sync_loop_cadence_() {
  uint32_t ms = LOOP_IDLE_MS;
  if (usb_serial_jtag_is_connected()) {
    // USB 连着时不进浅睡（见 pm_hold），熄屏触摸唤醒靠主循环轮询 INT 电平，
    // 必须保持 16ms 节拍；插线也意味着开发/充电，不差这点电
    ms = LOOP_FAST_MS;
  } else {
    int mode = miot_t3pro_core_loop_mode();
    if (mode >= 2) {
      ms = LOOP_FAST_MS;
    } else if (mode == 1 || this->net_busy_) {
      // 熄屏每日对时用 100ms：WiFi 组件的连接状态机跑在组件 loop 阶段，
      // 静默的 60s 节拍会把连网/事件处理拖到分钟级
      ms = LOOP_ADV_MS;
    }
  }
  esphome::App.set_loop_interval(ms);
}

void MiotT3Pro::factory_reset() {
  ESP_LOGW(TAG, "clearing Mi Home bind identity and rebooting");
  miot_t3pro_core_factory_reset();
  esphome::App.safe_reboot();
}

}  // namespace miot_t3pro
