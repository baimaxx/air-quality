#pragma once
// 临时诊断：把 esp_pm 的浅睡计数、占用中的电源锁和各 CPU 档位时间占比
// 汇总成一行日志。计数器是 esp_pm 的私有静态变量，只能从
// esp_pm_dump_locks 的文本输出里取；写内存流再解析，避免整段多行输出
// （电池上没有串口，这行走 API 日志流带回）。定位完删掉本文件和调用。
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <esp_log.h>
#include <esp_pm.h>
#include <esp_wifi.h>

static void pm_diag_report() {
  char *buf = nullptr;
  size_t len = 0;
  FILE *f = open_memstream(&buf, &len);
  if (f == nullptr)
    return;
  esp_pm_dump_locks(f);
  fclose(f);
  if (buf == nullptr)
    return;

  unsigned sleep_cnt = 0, reject_cnt = 0;
  int sleep_pct = -1, apb_max_pct = -1, cpu_max_pct = -1;
  char locks[96] = "";
  char *save = nullptr;
  for (char *line = strtok_r(buf, "\n", &save); line != nullptr;
       line = strtok_r(nullptr, "\n", &save)) {
    char nm[20] = "", tp[20] = "";
    int arg = 0, cnt = 0, taken = 0, pct = 0;
    long long t = 0;
    if (strstr(line, "light_sleep_counts:") != nullptr) {
      sscanf(line, "light_sleep_counts:%u light_sleep_reject_counts:%u",
             &sleep_cnt, &reject_cnt);
      continue;
    }
    // 锁行：name type arg count taken time pct（百分号前有空格，不匹配字面 %）
    if (sscanf(line, "%19s %19s %d %d %d %lld %d", nm, tp, &arg, &cnt,
               &taken, &t, &pct) == 7) {
      if (cnt > 0) {
        size_t used = strlen(locks);
        if (used < sizeof(locks) - 24)
          snprintf(locks + used, sizeof(locks) - used, "%s(%d) ", nm, cnt);
      }
      continue;
    }
    // 档位行：SLEEP/APB_MIN/APB_MAX/CPU_MAX 40 M <us> <pct>%
    unsigned freq = 0;
    if (sscanf(line, "%19s %u %*s %lld %d", nm, &freq, &t, &pct) == 4) {
      if (strcmp(nm, "SLEEP") == 0)
        sleep_pct = pct;
      else if (strcmp(nm, "APB_MAX") == 0)
        apb_max_pct = pct;
      else if (strcmp(nm, "CPU_MAX") == 0)
        cpu_max_pct = pct;
    }
  }
  free(buf);

  wifi_ps_type_t ps = WIFI_PS_NONE;
  esp_wifi_get_ps(&ps);
  ESP_LOGI("pmstat",
           "light_sleep=%u reject=%u | sleep%%=%d apbmax%%=%d cpu240%%=%d | "
           "wifips=%d | held=[%s]",
           sleep_cnt, reject_cnt, sleep_pct, apb_max_pct, cpu_max_pct, (int) ps,
           locks);
}
