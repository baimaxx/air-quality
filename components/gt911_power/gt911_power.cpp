#include "gt911_power.h"

#ifdef USE_ESP32

#include <cstring>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "driver/gpio.h"

namespace esphome::gt911_power {

static const char *const TAG = "gt911_pwr";

static constexpr uint16_t CONFIG_REG = 0x8047;
static constexpr size_t CONFIG_LEN = 186;   // 0x8047 ~ 0x8100
static constexpr size_t CONFIG_SUM_IDX = 184;  // 0x80FF
static constexpr size_t IDX_VERSION = 0;
static constexpr size_t IDX_GESTURE_CTRL = 0x8074 - CONFIG_REG;  // 双击间隔
static constexpr size_t IDX_GESTURE_SW1 = 0x8075 - CONFIG_REG;
static constexpr size_t IDX_GESTURE_SW2 = 0x8076 - CONFIG_REG;
static constexpr size_t IDX_LOW_POWER = 0x8055 - CONFIG_REG;
static constexpr size_t IDX_MODULE_SW1 = 0x804D - CONFIG_REG;
static constexpr size_t IDX_MODULE_SW2 = 0x804E - CONFIG_REG;
static constexpr size_t IDX_REFRESH = 0x8056 - CONFIG_REG;

static constexpr uint8_t GESTURE_SW_DOUBLE_TAP = 0x02;
// 写命令后等 INT 变低的上限；实测切换有明显滞后，太快判定会误伤
static constexpr uint32_t GESTURE_CONFIRM_TIMEOUT_MS = 1000;

bool GT911Power::read_reg_(uint16_t reg, uint8_t *data, size_t len) {
  uint8_t addr[2] = {static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(reg & 0xFF)};
  return this->write(addr, 2) == i2c::ERROR_OK && this->read(data, len) == i2c::ERROR_OK;
}

bool GT911Power::write_reg_(uint16_t reg, uint8_t value) {
  uint8_t buf[3] = {static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(reg & 0xFF), value};
  return this->write(buf, 3) == i2c::ERROR_OK;
}

bool GT911Power::read_config_(uint8_t *buf) { return this->read_reg_(CONFIG_REG, buf, CONFIG_LEN); }

// 分辨率字段（0x8048..0x804B）为 0 说明配置区不可信：可能是芯片在
// Reset/Gesture 等不映射配置区的状态，或 NVM 已损坏。这种数据绝不能写回，
// 否则会把 0 分辨率等垃圾写进芯片，触摸坐标异常（点不动/乱滚）
static bool config_sane(const uint8_t *cfg) {
  uint16_t x = cfg[1] | (static_cast<uint16_t>(cfg[2]) << 8);
  uint16_t y = cfg[3] | (static_cast<uint16_t>(cfg[4]) << 8);
  return x >= 100 && y >= 100;
}

bool GT911Power::write_config_(uint8_t *buf) {
  if (!config_sane(buf)) {
    ESP_LOGE(TAG, "refuse to write invalid config");
    return false;
  }
  // 版本号递增，芯片才会把新数据当成新版本接纳；'A'~'Z'，其它值按 +1
  // 不置 Config_Fresh(0x8100)：只改本次运行的 RAM 配置，不写 NVM ——
  // NVM 被写坏后芯片会带着 0 分辨率启动，触摸坐标全乱（点不动/乱滚）。
  // 手势配置只在熄屏期间需要，唤醒 reset 后恢复出厂配置正好。
  uint8_t ver = buf[IDX_VERSION];
  if (ver >= 'A' && ver < 'Z') {
    buf[IDX_VERSION] = ver + 1;
  } else if (ver == 'Z') {
    buf[IDX_VERSION] = 'A';
  } else {
    buf[IDX_VERSION] = ver == 0xFF ? 1 : ver + 1;
  }
  uint8_t sum = 0;
  for (size_t i = 0; i < CONFIG_SUM_IDX; i++)
    sum += buf[i];
  buf[CONFIG_SUM_IDX] = static_cast<uint8_t>(~sum + 1);

  uint8_t payload[2 + CONFIG_LEN];
  payload[0] = static_cast<uint8_t>(CONFIG_REG >> 8);
  payload[1] = static_cast<uint8_t>(CONFIG_REG & 0xFF);
  memcpy(payload + 2, buf, CONFIG_LEN);
  return this->write(payload, sizeof(payload)) == i2c::ERROR_OK;
}

bool GT911Power::reset_chip_() {
  if (this->int_gpio_ < 0 || this->reset_pin_ == nullptr)
    return false;
  auto gpio = static_cast<gpio_num_t>(this->int_gpio_);
  // GT911 上电/复位期间靠 INT 电平选 I2C 地址：拉低 = 0x5D，与驱动初始化一致
  gpio_set_direction(gpio, GPIO_MODE_OUTPUT);
  gpio_set_level(gpio, 0);
  this->reset_pin_->digital_write(false);
  delay(10);
  this->reset_pin_->digital_write(true);
  delay(30);
  gpio_set_direction(gpio, GPIO_MODE_INPUT);
  // 手册 4.3：INT 交还输入后至少等 50ms 再访问配置区，否则配置可能读回 0
  delay(60);
  // 等芯片启动：产品 ID 读到 ACK 即认为就绪
  uint8_t id[4];
  for (int i = 0; i < 10; i++) {
    if (this->read_reg_(0x8140, id, 4))
      return true;
    delay(10);
  }
  return false;
}

bool GT911Power::is_normal_() {
  uint8_t id[4] = {0};
  return this->read_reg_(0x8140, id, sizeof(id)) && id[0] == '9' && id[1] == '1' && id[2] == '1';
}

// 0x8140 在 Normal 模式是产品 ID（"911"），在 Gesture 模式变成手势 ID
// "GEST"（手册 3.3/3.4 寄存器共址），比看 INT 电平更可靠
int GT911Power::read_mode_() {
  uint8_t id[4] = {0};
  if (!this->read_reg_(0x8140, id, sizeof(id)))
    return -1;
  if (id[0] == 'G' && id[1] == 'E' && id[2] == 'S' && id[3] == 'T')
    return 1;
  return 0;
}

bool GT911Power::enter_gesture() {
  if (this->in_gesture_)
    return true;
  if (this->int_gpio_ < 0 || this->reset_pin_ == nullptr)
    return false;

  // 每次入睡都读一遍配置：万一上次没写成功（或换过芯片），这里能自愈。
  // 读回不可信（失败或分辨率全 0）时先复位芯片再读一次：芯片在
  // Reset/Gesture 等状态下配置区不映射，此时把 0 写回去会毁掉触摸配置
  uint8_t cfg[CONFIG_LEN];
  if (!this->read_config_(cfg) || !config_sane(cfg)) {
    ESP_LOGW(TAG, "config read invalid (first try), reset chip and retry");
    if (this->reset_chip_()) {
      this->gesture_sent_ = false;
      this->in_gesture_ = false;
    }
    if (!this->read_config_(cfg) || !config_sane(cfg)) {
      uint8_t id[4] = {0};
      bool id_ok = this->read_reg_(0x8140, id, sizeof(id));
      ESP_LOGE(TAG,
               "config still invalid after reset (id=%s %02X %02X %02X %02X, cfg=%02X %02X %02X %02X %02X), "
               "keep normal touch wake",
               id_ok ? "ok" : "ERR", id[0], id[1], id[2], id[3], cfg[0], cfg[1], cfg[2], cfg[3], cfg[4]);
      return false;
    }
  }
  // 只开双击唤醒：其它手势（滑动/写字）关掉，行为可预测
  bool changed = false;
  if (cfg[IDX_GESTURE_SW1] != 0x00) {
    cfg[IDX_GESTURE_SW1] = 0x00;
    changed = true;
  }
  if (cfg[IDX_GESTURE_SW2] != GESTURE_SW_DOUBLE_TAP) {
    cfg[IDX_GESTURE_SW2] = GESTURE_SW_DOUBLE_TAP;
    changed = true;
  }
  // 双击间隔 0 = 芯片默认 1.5s，比出厂常见的 300ms 宽容；保留 bit7 增益位
  if ((cfg[IDX_GESTURE_CTRL] & 0x7F) != 0) {
    cfg[IDX_GESTURE_CTRL] &= 0x80;
    changed = true;
  }
  if (changed) {
    ESP_LOGI(TAG, "cfg before patch: ver=%u msw1=%02X msw2=%02X lpctl=%02X refresh=%02X res=%ux%u",
             (unsigned) cfg[IDX_VERSION], (unsigned) cfg[IDX_MODULE_SW1], (unsigned) cfg[IDX_MODULE_SW2],
             (unsigned) cfg[IDX_LOW_POWER], (unsigned) cfg[IDX_REFRESH],
             (unsigned) (cfg[1] | (cfg[2] << 8)), (unsigned) (cfg[3] | (cfg[4] << 8)));
    if (!this->write_config_(cfg)) {
      ESP_LOGW(TAG, "gesture config write failed, keep normal touch wake");
      return false;
    }
    delay(10);
    // 回读确认真的写进去了，避免"以为进了手势模式、实际双击无效"
    uint8_t check[CONFIG_LEN];
    if (!this->read_config_(check) || check[IDX_GESTURE_SW2] != GESTURE_SW_DOUBLE_TAP ||
        check[IDX_GESTURE_SW1] != 0x00) {
      ESP_LOGW(TAG, "gesture config verify failed, keep normal touch wake");
      return false;
    }
    ESP_LOGI(TAG, "gesture config committed (new ver=%u)", (unsigned) check[IDX_VERSION]);
  }

  // 命令 8 > 0x07：必须先写 0x8046 再写 0x8040
  if (!this->write_reg_(0x8046, 0x08) || !this->write_reg_(0x8040, 0x08)) {
    ESP_LOGW(TAG, "gesture command failed, keep normal touch wake");
    return false;
  }
  this->gesture_sent_ = true;
  // 清掉可能残留的手势事件（手册 7.1：条件不满足时 host 也要清 0x814B），
  // 否则一入睡就会被旧事件当成双击
  this->write_reg_(0x814B, 0x00);

  // 命令生效不是瞬时的（实测滞后数百 ms 才真正切过去），轮询模式寄存器确认
  uint32_t waited = 0;
  int mode = -1;
  while (waited < GESTURE_CONFIRM_TIMEOUT_MS) {
    mode = this->read_mode_();
    if (mode == 1)
      break;
    delay(20);
    waited += 20;
  }
  if (mode != 1) {
    ESP_LOGW(TAG, "gesture mode not confirmed after %ums (mode=%d), reset to normal wake",
             (unsigned) waited, mode);
    // 芯片可能停在半切换状态：reset 回 Normal，确保上层按低电平唤醒是安全的
    if (this->reset_chip_()) {
      this->gesture_sent_ = false;
      this->in_gesture_ = false;
    }
    return false;
  }
  this->in_gesture_ = true;
  ESP_LOGI(TAG, "gesture mode on (ver=%u res=%ux%u, GEST after %ums, INT=%d)", (unsigned) cfg[IDX_VERSION],
           (unsigned) (cfg[1] | (static_cast<uint16_t>(cfg[2]) << 8)),
           (unsigned) (cfg[3] | (static_cast<uint16_t>(cfg[4]) << 8)), (unsigned) waited,
           gpio_get_level(static_cast<gpio_num_t>(this->int_gpio_)));
  return true;
}

bool GT911Power::exit_gesture() {
  if (!this->gesture_sent_)
    return true;

  // 0x814B 只在手势模式可写（Normal 下是只读的分辨率寄存器），先清掉残留手势
  this->write_reg_(0x814B, 0x00);
  // 首选命令 0 回 Normal，不碰复位脚：实测复位后芯片的配置区会长时间读回
  // 全 0（分辨率校验不通过），下次入睡进不了手势模式，双击唤醒就此消失
  if (this->write_reg_(0x8040, 0x00)) {
    // 模式切换不是瞬时的，轮询产品 ID 最多 300ms 再判失败
    bool normal = false;
    for (int i = 0; i < 10 && !normal; i++) {
      delay(20);
      normal = this->is_normal_();
    }
    if (normal) {
      this->write_reg_(0x814E, 0x00);
      this->gesture_sent_ = false;
      this->in_gesture_ = false;
      ESP_LOGI(TAG, "gesture mode off (cmd 0, INT=%d)",
               gpio_get_level(static_cast<gpio_num_t>(this->int_gpio_)));
      return true;
    }
    uint8_t id[4] = {0};
    this->read_reg_(0x8140, id, sizeof(id));
    ESP_LOGW(TAG, "cmd 0 exit unconfirmed (id=%02X %02X %02X %02X), reset fallback", id[0], id[1],
             id[2], id[3]);
  } else {
    ESP_LOGW(TAG, "cmd 0 write failed, reset fallback");
  }

  // 兜底：复位回 Normal（手册 7.1 的官方流程），每次都要用产品 ID "911" 验证
  for (int attempt = 0; attempt < 2; attempt++) {
    if (this->reset_chip_() && this->is_normal_()) {
      this->write_reg_(0x814E, 0x00);
      this->gesture_sent_ = false;
      this->in_gesture_ = false;
      ESP_LOGI(TAG, "gesture mode off (reset, INT=%d)",
               gpio_get_level(static_cast<gpio_num_t>(this->int_gpio_)));
      return true;
    }
    ESP_LOGW(TAG, "reset attempt %d did not return to normal", attempt + 1);
  }
  // 保持 gesture_sent_，下次唤醒/入睡再试，避免芯片残留在手势模式
  ESP_LOGE(TAG, "reset retry failed, chip may still be in gesture mode");
  return false;
}

void GT911Power::dump_config() {
  ESP_LOGCONFIG(TAG, "GT911 gesture power");
  ESP_LOGCONFIG(TAG, "  INT gpio: %d", this->int_gpio_);
  LOG_PIN("  Reset pin: ", this->reset_pin_);
}

}  // namespace esphome::gt911_power

#endif