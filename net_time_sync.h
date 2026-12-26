#pragma once
#include <stdbool.h>
#include "esp_sntp.h"

/* 显式重新发起一次 SNTP 请求：开机/每日对时/联网维护连上 WiFi 后调用。
 * SNTP 配置的 update_interval 只设了 7 天，不能填 never：0xFFFFFFFF 会让
 * lwIP 收到回包后 sys_timeout 溢出断言崩溃。 */
static inline void net_sntp_resync(void) {
  (void) esp_sntp_get_sync_status();
  esp_sntp_restart();
}

static inline bool net_sntp_synced(void) {
  return esp_sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED;
}
