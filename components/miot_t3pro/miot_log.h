#pragma once

/* ESPHome 把 ESP-IDF 日志裁到 ERROR（LOG_MAXIMUM_LEVEL=1），组件源码里的
 * ESP_LOGI/W 会被编译掉。组件（含 SDK 移植文件）统一走这个桥，
 * 由 C++ 侧转进 ESPHome logger，级别跟随 yaml 的 logger: level。 */

#ifdef __cplusplus
extern "C" {
#endif

/* level: 0=error 1=warn 2=info（与 miot_port.h 的 MIOT_LOG_* 一致） */
void miot_t3pro_log(int level, const char *tag, const char *fmt, ...);

#ifdef __cplusplus
}
#endif
