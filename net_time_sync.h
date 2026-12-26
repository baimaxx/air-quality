#pragma once
#include <stdbool.h>
#include "esp_sntp.h"

/* 强制重新发起一次 SNTP 请求。SNTP update_interval 设为 never 后，
 * 首次同步成功便不再轮询；每日对时/手动维护窗口需要显式重启 SNTP。 */
static inline void net_sntp_resync(void) {
  (void) esp_sntp_get_sync_status();
  esp_sntp_restart();
}

static inline bool net_sntp_synced(void) {
  return esp_sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED;
}
