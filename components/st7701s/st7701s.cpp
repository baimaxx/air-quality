#ifdef USE_ESP32_VARIANT_ESP32S3
#include "st7701s.h"
#include "esphome/core/gpio.h"
#include "esphome/core/log.h"
#include <driver/gpio.h>
#include <esp_heap_caps.h>

namespace esphome::st7701s {

// bounce buffer 行数必须是 640 的约数：驱动要求 fb_size % bb_size == 0
// （614400 字节 ÷ (480×行数×2)）。驱动在内部 DMA 内存里分配两块，唤醒重建
// 面板时必须有这么两块连续空闲块，否则降级：行数越少内存要求越低。
// 最后 0 行 = 不用 bounce buffer（无内部内存分配，画面撕裂/滚动风险）。
static constexpr int BOUNCE_LINES[] = {10, 8, 5, 4, 0};
// 熄屏时按同样顺序尝试预占一对内存，请求参数与驱动完全一致（见 reserve_buffers_）
static constexpr int RESERVE_LINES[] = {10, 8, 5, 4};

void ST7701S::setup() {
  this->spi_setup();
  this->write_init_sequence_();
  if (!this->panel_start()) {
    this->mark_failed();
    return;
  }
}

esp_lcd_rgb_panel_config_t ST7701S::build_rgb_config_(int bounce_lines) {
  esp_lcd_rgb_panel_config_t config{};
  config.flags.fb_in_psram = 1;
  config.bounce_buffer_size_px = this->width_ * bounce_lines;
  config.num_fbs = 1;
  config.timings.h_res = this->width_;
  config.timings.v_res = this->height_;
  config.timings.hsync_pulse_width = this->hsync_pulse_width_;
  config.timings.hsync_back_porch = this->hsync_back_porch_;
  config.timings.hsync_front_porch = this->hsync_front_porch_;
  config.timings.vsync_pulse_width = this->vsync_pulse_width_;
  config.timings.vsync_back_porch = this->vsync_back_porch_;
  config.timings.vsync_front_porch = this->vsync_front_porch_;
  config.timings.flags.pclk_active_neg = this->pclk_inverted_;
  config.timings.pclk_hz = this->pclk_frequency_;
  config.clk_src = LCD_CLK_SRC_PLL240M;
  size_t data_pin_count = sizeof(this->data_pins_) / sizeof(this->data_pins_[0]);
  for (size_t i = 0; i != data_pin_count; i++) {
    config.data_gpio_nums[i] = static_cast<gpio_num_t>(this->data_pins_[i]->get_pin());
  }
  config.data_width = data_pin_count;
  config.disp_gpio_num = GPIO_NUM_NC;
  config.hsync_gpio_num = static_cast<gpio_num_t>(this->hsync_pin_->get_pin());
  config.vsync_gpio_num = static_cast<gpio_num_t>(this->vsync_pin_->get_pin());
  config.de_gpio_num = static_cast<gpio_num_t>(this->de_pin_->get_pin());
  config.pclk_gpio_num = static_cast<gpio_num_t>(this->pclk_pin_->get_pin());
  return config;
}

bool ST7701S::panel_start() {
  if (this->handle_ != nullptr)
    return true;
  this->release_reserve_();
  esph_log_i(TAG, "rebuild: internal dma free %u largest %u, reserved tier %d",
             (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT),
             (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT),
             this->reserved_lines_);
  // 熄屏时能预留到的档位就是唤醒时最可能成功的档位：直接从它开始，
  // 少跑必败的高档位（每次失败要分配再释放 fb/bounce，还会加剧碎片）
  size_t start = 0;
  if (this->reserved_lines_ != 0) {
    for (size_t i = 0; i < sizeof(BOUNCE_LINES) / sizeof(BOUNCE_LINES[0]); i++) {
      if (BOUNCE_LINES[i] == this->reserved_lines_) {
        start = i;
        break;
      }
    }
  }
  for (size_t idx = start; idx < sizeof(BOUNCE_LINES) / sizeof(BOUNCE_LINES[0]); idx++) {
    int bounce_lines = BOUNCE_LINES[idx];
    auto config = this->build_rgb_config_(bounce_lines);
    esp_err_t err = esp_lcd_new_rgb_panel(&config, &this->handle_);
    if (err != ESP_OK) {
      esph_log_w(TAG, "lcd_new_rgb_panel failed (bounce %d lines): %s", bounce_lines, esp_err_to_name(err));
      this->handle_ = nullptr;
      continue;
    }
    err = esp_lcd_panel_reset(this->handle_);
    if (err == ESP_OK)
      err = esp_lcd_panel_init(this->handle_);
    if (err != ESP_OK) {
      esph_log_w(TAG, "lcd panel reset/init failed (bounce %d lines): %s", bounce_lines, esp_err_to_name(err));
      esp_lcd_panel_del(this->handle_);
      this->handle_ = nullptr;
      continue;
    }
    this->pclk_current_ = this->pclk_frequency_;
    this->reserved_lines_ = bounce_lines;
    esph_log_i(TAG, "panel started (bounce %d lines)", bounce_lines);
    return true;
  }
  // 全部降级都失败：把预留抢回来，下次唤醒再试
  this->reserve_buffers_();
  return false;
}

void ST7701S::panel_stop() {
  if (this->handle_ == nullptr)
    return;
  esp_err_t err = esp_lcd_panel_del(this->handle_);
  if (err != ESP_OK) {
    // 销毁失败时保持原样，宁可费电也不能让 handle 悬空
    esph_log_e(TAG, "panel del failed: %s", esp_err_to_name(err));
    return;
  }
  this->handle_ = nullptr;
  this->pclk_current_ = 0;
  esph_log_i(TAG, "panel stopped (dma off, pm lock released)");
  this->reserve_buffers_();
}

void ST7701S::reserve_buffers_() {
  // 请求参数与驱动保持一致：heap_caps_aligned_calloc(int_mem_align=4, 1, 480×行数×2)。
  // TLSF 对两个请求做同样的尺寸取整，唤醒释放后驱动能原样拿回这两块。
  // 放不下两块就整体降一档，保证预占的是一对可用块而不是半对。
  for (int lines : RESERVE_LINES) {
    this->release_reserve_();
    const size_t bytes = this->width_ * lines * 2;
    for (auto &buf : this->bb_reserve_)
      buf = heap_caps_aligned_calloc(4, 1, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
    if (this->bb_reserve_[0] != nullptr && this->bb_reserve_[1] != nullptr) {
      this->reserved_lines_ = lines;
      ESP_LOGI(TAG, "bb reserve ok (%d lines, %u bytes each), internal dma free %u largest %u", lines,
               (unsigned) bytes,
               (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT),
               (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT));
      return;
    }
  }
  this->release_reserve_();
  this->reserved_lines_ = 0;
  ESP_LOGW(TAG, "bb reserve FAIL, internal dma free %u largest %u",
           (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT),
           (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT));
}

void ST7701S::release_reserve_() {
  for (auto &buf : this->bb_reserve_) {
    if (buf != nullptr) {
      free(buf);
      buf = nullptr;
    }
  }
}

void ST7701S::update_pclk_frequency(uint32_t freq_hz) {
  if (this->handle_ == nullptr || freq_hz == 0)
    return;
  if (freq_hz == this->pclk_current_)
    return;
  esp_err_t err = esp_lcd_rgb_panel_set_pclk(this->handle_, freq_hz);
  if (err != ESP_OK) {
    esph_log_e(TAG, "set_pclk %uHz failed: %s", (unsigned) freq_hz, esp_err_to_name(err));
    return;
  }
  this->pclk_current_ = freq_hz;
  esph_log_i(TAG, "pclk -> %uHz", (unsigned) freq_hz);
}

void ST7701S::loop() {
  // 原版每次 loop 都 restart，会周期性打断 RGB DMA，画面上下跳动。
  // 只在面板确实停摆时才需要重启，正常运行时不要动它。
}

void ST7701S::draw_pixels_at(int x_start, int y_start, int w, int h, const uint8_t *ptr, display::ColorOrder order,
                             display::ColorBitness bitness, bool big_endian, int x_offset, int y_offset, int x_pad) {
  // 熄屏期间面板已被 panel_stop() 销毁，LVGL 暂停后不应再有绘制；
  // 万一有（唤醒/熄屏竞态），直接丢弃，不能把数据写进悬空句柄。
  if (w <= 0 || h <= 0 || this->handle_ == nullptr)
    return;
  // if color mapping is required, pass the buck.
  // note that endianness is not considered here - it is assumed to match!
  if (bitness != display::COLOR_BITNESS_565) {
    display::Display::draw_pixels_at(x_start, y_start, w, h, ptr, order, bitness, big_endian, x_offset, y_offset,
                                     x_pad);
    return;
  }
  x_start += this->offset_x_;
  y_start += this->offset_y_;
  esp_err_t err;
  // x_ and y_offset are offsets into the source buffer, unrelated to our own offsets into the display.
  if (x_offset == 0 && x_pad == 0 && y_offset == 0) {
    // we could deal here with a non-zero y_offset, but if x_offset is zero, y_offset probably will be so don't bother
    err = esp_lcd_panel_draw_bitmap(this->handle_, x_start, y_start, x_start + w, y_start + h, ptr);
  } else {
    // draw line by line
    auto stride = x_offset + w + x_pad;
    for (int y = 0; y != h; y++) {
      err = esp_lcd_panel_draw_bitmap(this->handle_, x_start, y + y_start, x_start + w, y + y_start + 1,
                                      ptr + ((y + y_offset) * stride + x_offset) * 2);
      if (err != ESP_OK)
        break;
    }
  }
  if (err != ESP_OK) {
    esph_log_e(TAG, "lcd_lcd_panel_draw_bitmap failed: %s", esp_err_to_name(err));
  }
}

void ST7701S::draw_pixel_at(int x, int y, Color color) {
  if (this->is_point_clipped(x, y))
    return;  // NOLINT

  switch (this->rotation_) {
    case display::DISPLAY_ROTATION_0_DEGREES:
      break;
    case display::DISPLAY_ROTATION_90_DEGREES:
      std::swap(x, y);
      x = this->width_ - x - 1;
      break;
    case display::DISPLAY_ROTATION_180_DEGREES:
      x = this->width_ - x - 1;
      y = this->height_ - y - 1;
      break;
    case display::DISPLAY_ROTATION_270_DEGREES:
      std::swap(x, y);
      y = this->height_ - y - 1;
      break;
  }
  auto pixel = convert_big_endian(display::ColorUtil::color_to_565(color));

  this->draw_pixels_at(x, y, 1, 1, (const uint8_t *) &pixel, display::COLOR_ORDER_RGB, display::COLOR_BITNESS_565, true,
                       0, 0, 0);
  this->feed_wdt_per_pixel_();
}

void ST7701S::panel_sleep_in() {
  // setup() 结尾调过 spi_teardown() 释放总线（初始化序列发完就不需要了），
  // 所以这里必须重新 spi_setup()，否则 delegate 是 Dummy，
  // 只会打印 "SPIDevice not initialised"，命令根本发不出去。
  this->spi_setup();
  this->write_command_(0x28);  // display off
  this->write_command_(0x10);  // sleep in
  this->spi_teardown();
  esph_log_i(TAG, "panel sleep in");
}

void ST7701S::panel_sleep_out() {
  this->spi_setup();
  this->write_command_(0x11);  // sleep out
  delay(120);                  // 数据手册：SLEEP OUT 后至少 120ms 才能 DISPON
  this->write_command_(0x29);  // display on
  this->spi_teardown();
  esph_log_i(TAG, "panel sleep out");
}

void ST7701S::write_command_(uint8_t value) {
  this->enable();
  if (this->dc_pin_ == nullptr) {
    this->write(value, 9);
  } else {
    this->dc_pin_->digital_write(false);
    this->write_byte(value);
    this->dc_pin_->digital_write(true);
  }
  this->disable();
}

void ST7701S::write_data_(uint8_t value) {
  this->enable();
  if (this->dc_pin_ == nullptr) {
    this->write(value | 0x100, 9);
  } else {
    this->dc_pin_->digital_write(true);
    this->write_byte(value);
  }
  this->disable();
}

/**
 * this relies upon the init sequence being well-formed, which is guaranteed by the Python init code.
 */

void ST7701S::write_sequence_(uint8_t cmd, size_t len, const uint8_t *bytes) {
  this->write_command_(cmd);
  while (len-- != 0)
    this->write_data_(*bytes++);
}

void ST7701S::write_init_sequence_() {
  for (size_t i = 0; i != this->init_sequence_.size();) {
    uint8_t cmd = this->init_sequence_[i++];
    size_t len = this->init_sequence_[i++];
    if (len == ST7701S_DELAY_FLAG) {
      ESP_LOGV(TAG, "Delay %dms", cmd);
      delay(cmd);
    } else {
      this->write_sequence_(cmd, len, &this->init_sequence_[i]);
      i += len;
      ESP_LOGV(TAG, "Command %X, %d bytes", cmd, len);
      if (cmd == SW_RESET_CMD)
        delay(6);
    }
  }
  // st7701 does not appear to support axis swapping
  this->write_sequence_(CMD2_BKSEL, sizeof(CMD2_BK0), CMD2_BK0);
  this->write_command_(SDIR_CMD);  // this is in the BK0 command set
  this->write_data_(this->mirror_x_ ? 0x04 : 0x00);
  uint8_t val = this->color_mode_ == display::COLOR_ORDER_BGR ? 0x08 : 0x00;
  if (this->mirror_y_)
    val |= 0x10;
  this->write_command_(MADCTL_CMD);
  this->write_data_(val);
  ESP_LOGD(TAG, "write MADCTL %X", val);
  this->write_command_(this->invert_colors_ ? INVERT_ON : INVERT_OFF);
  // can't avoid this inline delay due to the need to complete setup before anything else tries to draw.
  delay(120);  // NOLINT
  this->write_command_(SLEEP_OUT);
  this->write_command_(DISPLAY_ON);
  this->spi_teardown();  // SPI not needed after this
  delay(10);
}

void ST7701S::dump_config() {
  ESP_LOGCONFIG("", "ST7701S RGB LCD");
  ESP_LOGCONFIG(TAG,
                "  Height: %u\n"
                "  Width: %u",
                this->height_, this->width_);
  LOG_PIN("  CS Pin: ", this->cs_);
  LOG_PIN("  DC Pin: ", this->dc_pin_);
  LOG_PIN("  DE Pin: ", this->de_pin_);
  LOG_PIN("  Reset Pin: ", this->reset_pin_);
  size_t data_pin_count = sizeof(this->data_pins_) / sizeof(this->data_pins_[0]);
  char pin_summary[GPIO_SUMMARY_MAX_LEN];
  for (size_t i = 0; i != data_pin_count; i++) {
    this->data_pins_[i]->dump_summary(pin_summary, sizeof(pin_summary));
    ESP_LOGCONFIG(TAG, "  Data pin %d: %s", i, pin_summary);
  }
  ESP_LOGCONFIG(TAG, "  SPI Data rate: %dMHz", (unsigned) (this->data_rate_ / 1000000));
}

}  // namespace esphome::st7701s
#endif  // USE_ESP32_VARIANT_ESP32S3
