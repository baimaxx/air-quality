/*
 * 米家智能温湿度计 3 Pro（MJWSD07MMC / PID 0x9AB9）BLE 模拟 —— ESPHome 组件核心。
 *
 * 移植自 miot-ble-sdk（https://github.com/haohaozi328-arch/miot-ble-sdk，Non-Commercial）
 * 的 esp32/t3pro_adv 示例 app_main.c，改动只有：
 *   - 去掉模拟读数 sim_tick()，读数由 ESPHome 侧（SCD41）经 miot_t3pro_set_readings() 传入
 *   - 去掉 BOOT 按键任务（本板没有可用按键；ADV_CONN_ALWAYS 行为保留：广播常可连接）
 *   - 主循环从 app_main 的 for(;;) 改为由 ESPHome Component::loop() 调 miot_t3pro_core_poll()
 *   - 恢复出厂只擦 t3pro 命名空间（原示例 nvs_flash_erase() 会连 ESPHome 配置一起清掉）
 *
 * 链路：GATT 0xFE95（绑定/登录/spec 属性）+ MiBeacon v5 加密广播（网关上报）
 *      绑定 REGISTER(0xA2) → ECDH → 云下发 did → 0x11；登录 0x24 → 0x21
 */
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdbool.h>
#include <math.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "nvs.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include "miot_auth.h"
#include "miot_device.h"
#include "miot_beacon.h"
#include "miot_profiles.h"
#include "gatt_miot.h"
#include "miot_log.h"

void miot_port_esp32_crypto_init(void);

static const char *TAG = "T3PRO";

/* ---------------- 日志桥 ---------------- */
typedef void (*miot_log_fn_t)(int level, const char *tag, const char *msg);
static miot_log_fn_t s_log_fn;

void miot_t3pro_core_set_log(miot_log_fn_t fn) { s_log_fn = fn; }

static void vlog(int level, const char *tag, const char *fmt, va_list ap)
{
    char buf[192];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    if (s_log_fn) {
        s_log_fn(level, tag, buf);
    } else {
        /* 桥还没装（组件 setup 之前）：直接走 printf，SDK 的 alog 也是这条路 */
        printf("[%s] %s\n", tag, buf);
    }
}

static void t3log(int level, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vlog(level, TAG, fmt, ap);
    va_end(ap);
}

void miot_t3pro_log(int level, const char *tag, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vlog(level, tag, fmt, ap);
    va_end(ap);
}

#define T3PRO_PID      0x9AB9    /* 米家智能温湿度计 3 Pro 国区 pdid 39609 */
#define T3PRO_NAME     "MJWSD07MMC"
#define ADV_PERIOD_MS  1500      /* 一轮 4 帧 ≈ 6s 走完；网关侧够密 */
#define FRAME_SLOTS    4         /* 温/湿/CO₂/电量各占一帧，每轮都能轮到 CO₂ 和电量 */
/* 熄屏省电：平时静默，只在「传感器每轮读数更新后的连播窗口」里播（详见 adv_window_open）。
 * 没有单独的心跳广播：SCD41 每 10 分钟一轮读数就是天然的保活节拍。 */
#define ADV_BURST_MS    20000    /* 读数更新后连播时长（网关无 ACK，连播十几帧收稳） */
/* 独立命名空间：不得与 SDK 的 multi_dev 示例共用（见 t3pro_adv 注释） */
#define NVS_NS         "t3pro"
#define NVS_KEY_ID     "ident"
#define NVS_KEY_FCNT   "fcnt"
#define FCNT_BOOT_JUMP 20000u    /* 每次上电跳加，跨过网关已见的旧计数（防被当重放丢弃） */

/* 读数：温度 0.1℃ / 湿度 % / CO₂ ppm / 电量 %。上电先用占位值，SCD41 出数后由 set_readings 覆盖 */
static int16_t  v_temp = 250;
static uint8_t  v_hum  = 50;
static uint16_t v_co2  = 600;
static uint8_t  v_batt = 90;

static uint32_t s_fcnt;
static bool     s_inited;
static bool     s_synced;       /* NimBLE host 同步完成前不碰广播/属性 */

static const char *const k_names[FRAME_SLOTS] = {
    "temperature", "humidity", "co2", "battery"
};

static miot_auth_t   s_auth;
static miot_device_t s_dev;
static miot_port_t   s_port;

static uint8_t  s_mac_air[6];
static uint8_t  s_frame[32];
static int      s_idx;
static uint8_t  s_flen;
static int      s_logged_in;
static int      s_was_bound;
static uint32_t s_last_spec;    /* 上一次 spec 属性上报时刻 */
static uint32_t s_last_mmc_ms;  /* 上一次 ebe0ccc1 实时读数通知时刻 */
static uint32_t s_login_ms;     /* 本次登录完成时刻（F0 重发计时起点） */
static uint32_t s_rx_base;      /* 登录时的 App spec 帧计数 */
static uint8_t  s_f0_retry;     /* 已补发的 F0 次数 */
static uint32_t s_last_adv;     /* 上一次广播帧轮换时刻 */
static bool     s_screen_on = true;  /* 亮屏=持续广播；熄屏=只在每轮读数更新后连播 */
static bool     s_usb_connected;     /* USB 连着按调试态处理：持续广播，方便米家联调 */
static uint32_t s_burst_ms;     /* 最近一次（熄屏时）传感器周期喂数触发的连播起点 */

static uint32_t now_ms(void) { return (uint32_t) (esp_timer_get_time() / 1000); }

void miot_t3pro_core_log_heap(const char *when)
{
    t3log(2, "[heap] %s: int free=%u largest=%u | dma free=%u largest=%u",
          when,
          (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
          (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
          (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
          (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
}

static uint32_t port_time_now(void *user)
{
    (void) user;
    return now_ms();
}

static int gap_event_cb(struct ble_gap_event *event, void *arg);

/* ---------------- 身份持久化 ----------------
 * 绑定时云端下发的 did / cloud_sign / bind_key 全在这个 blob 里。
 * 丢了它，App 每次连接都会把设备当新设备重新绑定一遍。 */
static void id_save(void *user, const miot_auth_identity_t *id)
{
    (void) user;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    esp_err_t err = nvs_set_blob(h, NVS_KEY_ID, id, sizeof(*id));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    t3log(2, "identity saved (%s), did[0..3]=%02X %02X %02X %02X",
             err == ESP_OK ? "ok" : "FAIL", id->did[0], id->did[1], id->did[2], id->did[3]);
}

static bool id_load(void *user, miot_auth_identity_t *id)
{
    (void) user;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t len = sizeof(*id);
    esp_err_t err = nvs_get_blob(h, NVS_KEY_ID, id, &len);
    nvs_close(h);
    if (err != ESP_OK || len != sizeof(*id)) return false;
    t3log(2, "identity loaded, did[0..3]=%02X %02X %02X %02X",
             id->did[0], id->did[1], id->did[2], id->did[3]);
    return true;
}

static void fcnt_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u32(h, NVS_KEY_FCNT, s_fcnt);
    nvs_commit(h);
    nvs_close(h);
}

/* frame_cnt 掉电不回跳（防重放），每 10 帧落一次盘；上电再跳加一段，
 * 避免重启后从落盘值续发落在网关已见计数后面，被当重放整包丢弃 */
static void fcnt_load(void)
{
    uint32_t v = 1;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u32(h, NVS_KEY_FCNT, &v) != ESP_OK) v = 1;
        nvs_close(h);
    }
    s_fcnt = v + FCNT_BOOT_JUMP;
    fcnt_save();
}

/* ---------------- 日志与随机数 ---------------- */
static void port_log(void *user, int level, const char *tag, const char *fmt, ...)
{
    (void) user;
    va_list ap;
    va_start(ap, fmt);
    vlog(level, tag, fmt, ap);
    va_end(ap);
}

static int port_random(void *user, uint8_t *out, size_t len)
{
    (void) user;
    esp_fill_random(out, len);
    return 0;
}

/* ---------------- 广播 ---------------- */

/**
 * 编码第 idx 帧。
 *
 * 用 v5_nomac 而不是 v5：BLE 广播 service data 只有 23B 余量，带 MAC 的形态
 * 光帧头+MIC 就 18B，加温度 float32 对象 7B → 25B 超限（ble_gap_adv_set_fields
 * 返回 rc=4，广播发不出去）。网关/App 本来就从 BLE 地址拿 MAC。
 */
static int build_frame(int idx)
{
    miot_beacon_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.pid = T3PRO_PID;
    memcpy(cfg.mac_air, s_mac_air, 6);

    /* 未绑定：只发身份心跳（带 Capability、registered=0）。
     * 这一帧是 App「附近设备」列表的唯一依据，别掺任何对象数据进去。
     * FC 高字节必须带 bit9（solicited，=「设备请求被连接」）：hello 默认给 0x28，
     * App 点击添加后会一直等这一位才发起连接，等不到就 30s 报「连接超时」。 */
    if (!s_auth.bound) {
        int fl = miot_beacon_frame_hello(&cfg, s_fcnt, 2 /* 后绑定 */,
                                         s_frame, sizeof(s_frame));
        if (fl < 0) { t3log(0, "hello rc=%d", fl); return fl; }
        s_frame[1] = 0x2A;
        s_flen = (uint8_t) fl;
        return fl;
    }

    memcpy(cfg.beacon_key, s_auth.id.bind_key, 16);

    uint8_t objs[16];
    size_t n;
    switch (idx) {
    case 0:
        /* 3 Pro 专属对象号：0x5C01 float32 ℃（不是 3 mini 的 0x4C01） */
        n = miot_beacon_obj_f32(objs, MB_OBJ_TEMP_F32_5C, (float) v_temp / 10.0f);
        break;
    case 1:
        /* 0x5C02 uint8 %（不是 3 mini 的 0x4C02） */
        n = miot_beacon_obj_u8(objs, MB_OBJ_HUM_U8_5C, v_hum);
        break;
    case 2:
        /* CO₂ 0x601D u16 ppm（8.1029），独立一帧，不再和电量挤同一槽 */
        n = miot_beacon_obj_u16(objs, MB_OBJ_CO2_U16, v_co2);
        break;
    default:
        /* 电量 0x5003 u8 %（4.1003 按新系列公式 eid=0x4000|(siid<<10)|(piid-1000)） */
        n = miot_beacon_obj_u8(objs, MB_OBJ_BATT_U8_50, v_batt);
        break;
    }

    int fl = miot_beacon_frame_v5_nomac(&cfg, s_fcnt, objs, n, s_frame, sizeof(s_frame));
    if (fl < 0) {
        t3log(0, "frame rc=%d (crypto backend?)", fl);
        return fl;
    }
    s_flen = (uint8_t) fl;

    /* 广播和 GATT 读到同一组值：手机连上时页面显示的就是当前读数 */
    t3pro_update((float) v_temp / 10.0f, v_hum, v_co2, v_batt);
    return fl;
}

static void adv_start(void)
{
    if (ble_gap_adv_active()) return;        /* 已在广播，别重复启动（rc=6） */

    static const ble_uuid16_t uuid_fe95 = BLE_UUID16_INIT(0xFE95);

    uint8_t sd[32];
    int n = 0;
    sd[n++] = 0x95; sd[n++] = 0xFE;          /* MiBeacon service data */
    memcpy(sd + n, s_frame, s_flen);
    n += s_flen;

    struct ble_hs_adv_fields f;
    memset(&f, 0, sizeof(f));
    /* 必须显式带 16-bit Service UUID 列表：App 刷新数据时按 0xFE95 过滤扫描，
     * 只有 service data 没有 UUID 列表时 Android ScanFilter 匹配不上（扫不到 / 页面空）。
     * 31B 预算：uuid(4) + svc data(2+2+20) = 28，所以这里不放 flags。 */
    f.uuids16 = &uuid_fe95;
    f.num_uuids16 = 1;
    f.uuids16_is_complete = 1;
    f.svc_data_uuid16 = sd;
    f.svc_data_uuid16_len = (uint8_t) n;
    int rc = ble_gap_adv_set_fields(&f);
    if (rc != 0) {
        t3log(0, "adv_set_fields rc=%d (svc_data=%dB)", rc, n);
        return;
    }

    /* V2 信标帧：0x20 = 未注册。App 靠这一位判断该不该走绑定流程，
     * 绑定完成后改成 0x00，否则它会一直把设备当待添加。 */
    static uint8_t mfr[16];
    int m = 0;
    mfr[m++] = 0x8F; mfr[m++] = 0x03;
    mfr[m++] = 0x30;
    mfr[m++] = (uint8_t) (s_auth.bound ? 0x00 : 0x20);
    mfr[m++] = (uint8_t) (T3PRO_PID & 0xFF);
    mfr[m++] = (uint8_t) (T3PRO_PID >> 8);
    mfr[m++] = (uint8_t) s_fcnt;
    for (int i = 0; i < 6; i++) mfr[m++] = s_mac_air[i];
    mfr[m++] = 0x08;

    struct ble_hs_adv_fields rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.name = (const uint8_t *) T3PRO_NAME;
    rsp.name_len = sizeof(T3PRO_NAME) - 1;
    rsp.name_is_complete = 1;
    rsp.mfg_data = mfr;
    rsp.mfg_data_len = (uint8_t) m;
    if (ble_gap_adv_rsp_set_fields(&rsp) != 0) t3log(1, "adv_rsp set failed");

    struct ble_gap_adv_params p;
    memset(&p, 0, sizeof(p));
    p.conn_mode = BLE_GAP_CONN_MODE_UND;     /* 常可连接（示例默认，添加时无需按键） */
    p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    /* 未绑定 100~200ms 快速被发现；绑定后 800ms 保活（官方建议值） */
    p.itvl_min = s_auth.bound ? 800 : 160;
    p.itvl_max = s_auth.bound ? 800 : 320;

    rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER, &p,
                           gap_event_cb, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) t3log(0, "adv_start rc=%d", rc);
}

/* 重新广播：先停，避免 set_fields 在广播中改长度被拒 */
static void adv_refresh(void)
{
    if (gatt_miot_is_connected()) return;
    if (ble_gap_adv_active()) ble_gap_adv_stop();
    adv_start();
}

/* 此刻是否该广播：亮屏、USB 连着（调试）、未绑定（待添加/附近设备要靠广播被发现）
 * 时一直播；熄屏后静默，只在传感器每轮读数喂进来后的连播窗口里播。 */
static bool adv_window_open(uint32_t t)
{
    if (s_screen_on || s_usb_connected || !s_auth.bound) return true;
    return s_burst_ms && t - s_burst_ms < ADV_BURST_MS;
}

/* ---------------- GAP 事件 ---------------- */
static int gap_event_cb(struct ble_gap_event *event, void *arg)
{
    (void) arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            gatt_miot_on_connect(event->connect.conn_handle, BLE_ATT_MTU_DFLT);
            s_last_mmc_ms = 0;
            ble_gap_adv_stop();
            t3log(2, "phone connected -> adv stopped");
        } else {
            t3log(1, "connect failed status=%d", event->connect.status);
        }
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        gatt_miot_on_disconnect();
        miot_auth_on_disconnect(&s_auth);
        miot_device_session_reset(&s_dev);
        s_logged_in = 0;                      /* 下次 LOGIN 成功后重新塞会话密钥 */
        if (s_auth.bound != s_was_bound) {
            s_was_bound = s_auth.bound;
            build_frame(s_idx);
        }
        /* 不在这里无条件 adv_start：poll 按省电策略决定播不播（熄屏静默时断连保持静默） */
        t3log(2, "disconnected reason=0x%02x", event->disconnect.reason);
        return 0;

    case BLE_GAP_EVENT_MTU:
        gatt_miot_on_mtu(event->mtu.value);
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        /* 广播结束（非连接，例如被对端停止）：由 poll 按策略重启 */
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
        t3log(2, "subscribe attr=%u notify=%d",
                 event->subscribe.attr_handle, event->subscribe.cur_notify);
        gatt_miot_on_subscribe(event->subscribe.attr_handle, event->subscribe.cur_notify);
        return 0;

    default:
        return 0;
    }
}

/* ---------------- spec 属性上报（手机连着时用） ----------------
 * 广播是给网关的，这条是给手机的：App 详情页顶部读数走 spec，
 * 四个属性一次性推过去（siid/piid 与 t3pro_init 的属性表严格对应）。 */
static void spec_report(void)
{
    miot_spec_value_t pc[4];
    memset(pc, 0, sizeof(pc));
    pc[0].siid = 7; pc[0].piid = 1001; pc[0].type = MIOT_TYPE_FLOAT;
    pc[0].val.f = (float) v_temp / 10.0f;
    pc[1].siid = 7; pc[1].piid = 1002; pc[1].type = MIOT_TYPE_U8;
    pc[1].val.u8 = v_hum;
    pc[2].siid = 8; pc[2].piid = 1029; pc[2].type = MIOT_TYPE_U16;
    pc[2].val.u16 = v_co2;
    pc[3].siid = 4; pc[3].piid = 1003; pc[3].type = MIOT_TYPE_U8;
    pc[3].val.u8 = v_batt;
    miot_device_send_props_changed(&s_dev, pc, 4);
}

/* ---------------- 启动 ---------------- */
static void on_sync(void)
{
    t3log(2, "host synced, MAC %02X:%02X:%02X:%02X:%02X:%02X  bound=%d fcnt=%lu",
             s_mac_air[5], s_mac_air[4], s_mac_air[3],
             s_mac_air[2], s_mac_air[1], s_mac_air[0], s_auth.bound,
             (unsigned long) s_fcnt);

    s_synced = true;
    s_idx = 0;
    s_last_adv = now_ms();
    build_frame(s_idx);
    adv_start();
    gatt_miot_dump_handles();

    /* 绑定态决定 V2 帧的 registered 位，这里同步一次 */
    s_was_bound = s_auth.bound;
}

static void host_task(void *param)
{
    (void) param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* ---------------- 对 ESPHome 侧的接口 ---------------- */

void miot_t3pro_core_set_readings(float temp_c, float hum_pct, float co2_ppm)
{
    int16_t  nt = (int16_t) lroundf(temp_c * 10.0f);
    uint8_t  nh = (uint8_t) lroundf(fminf(fmaxf(hum_pct, 0.0f), 100.0f));
    /* 3 Pro spec 8.1029 量程 [400,5000] ppm，超范围云端拒收还可能把属性读口打坏 */
    uint16_t nc = (uint16_t) lroundf(fminf(fmaxf(co2_ppm, 400.0f), 5000.0f));
    /* 熄屏时调用方只在传感器出数那一拍喂数（每 10 分钟一轮）：每次都开连播窗口，
     * 即使数值和上一轮相同也照播，网关/云端靠这 10 分钟一拍的广播保活 */
    if (!s_screen_on) {
        s_burst_ms = now_ms();
        if (s_burst_ms == 0) s_burst_ms = 1;
        t3log(2, "sensor cycle (asleep) -> adv burst %us (%.1fC / %u%% / %uppm / batt %u%%)",
                 (unsigned) (ADV_BURST_MS / 1000),
                 (double) nt / 10.0, nh, nc, v_batt);
    }
    if (nt == v_temp && nh == v_hum && nc == v_co2) return;
    v_temp = nt;
    v_hum = nh;
    v_co2 = nc;
    t3log(2, "readings %.1fC / %u%% / %uppm / batt %u%%",
             (double) v_temp / 10.0, v_hum, v_co2, v_batt);
    /* spec GET 读的是 t3pro 属性表缓存（原先只在建广播帧时刷新，手机连着时
     * 读数变了 GET 会拿到旧值），读数一变就同步过去 */
    t3pro_update((float) v_temp / 10.0f, v_hum, v_co2, v_batt);
    gatt_miot_set_mmc_env((float) v_temp / 10.0f, v_hum, v_co2, v_batt);
}

void miot_t3pro_core_set_usb_connected(bool on)
{
    if (on == s_usb_connected) return;
    s_usb_connected = on;
    t3log(2, "usb %s -> adv %s", on ? "connected" : "disconnected",
             on ? "continuous (debug)" : "follows screen/burst policy");
}

void miot_t3pro_core_set_screen_on(bool on)
{
    if (on == s_screen_on) return;
    s_screen_on = on;
    s_burst_ms = 0;
    if (on) {
        s_last_adv = 0;                 /* 亮屏立刻轮换一帧并起播 */
        t3log(2, "screen on -> adv continuous");
    } else {
        t3log(2, "screen off -> adv quiet until next sensor cycle (burst %us)",
                 (unsigned) (ADV_BURST_MS / 1000));
    }
}

/* 主循环该跑多快：2=亮屏或手机连着（界面/会话交互），1=仅广播轮换（熄屏连播窗口
 * 或未绑定待添加），0=静默（只剩定时任务）。由组件映射成 loop_interval。 */
int miot_t3pro_core_loop_mode(void)
{
    if (s_screen_on || s_usb_connected || gatt_miot_is_connected()) return 2;
    if (!s_auth.bound || adv_window_open(now_ms())) return 1;
    return 0;
}

void miot_t3pro_core_set_battery(uint8_t batt)
{
    if (batt == v_batt) return;
    v_batt = batt;
    if (s_inited) {
        t3pro_update((float) v_temp / 10.0f, v_hum, v_co2, v_batt);
        gatt_miot_set_mmc_env((float) v_temp / 10.0f, v_hum, v_co2, v_batt);
    }
}

void miot_t3pro_core_init(void)
{
    miot_t3pro_core_log_heap("enter");
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BT);
    /* 帧里的 MAC 必须是 LSB 序：网关按扫描到的 BLE 地址 LSB 拼 nonce 解密 */
    for (int i = 0; i < 6; i++) s_mac_air[i] = mac[5 - i];

    miot_port_esp32_crypto_init();
    fcnt_load();

    /* 设备层：spec 属性 + 会话。t3pro_init 是 3 Pro 的真实 spec
     * （7.1001 温度 / 7.1002 湿度 / 8.1029 CO₂ / 4.1003 电量） */
    memset(&s_port, 0, sizeof(s_port));
    s_port.send_notify = gatt_miot_notify_spec;
    s_port.time_now    = port_time_now;
    s_port.random      = port_random;
    s_port.log         = port_log;

    miot_prop_t *tbl; size_t cnt;
    t3pro_init(&s_dev, &s_port, &tbl, &cnt);
    t3log(2, "spec table: %u props (7.1001 / 7.1002 / 8.1029 / 4.1003)", (unsigned) cnt);

    /* 认证层：notify 走 0x0010 / 0x0019，身份落 NVS */
    miot_auth_port_t ap;
    memset(&ap, 0, sizeof(ap));
    ap.notify_0010 = gatt_miot_notify_auth_0010;
    ap.notify_0019 = gatt_miot_notify_auth_0019;
    ap.save        = id_save;
    ap.load        = id_load;
    ap.random      = port_random;
    miot_auth_init(&s_auth, &ap);
    /* 已从 NVS 读回绑定态：先对齐，避免首次 poll 在主机同步前误判"刚绑定"去刷广播 */
    s_was_bound = s_auth.bound;

    /* ECDH 预生成（几百 ms）：放在 0xA2 处理里会让 device info 迟到、App 以 -51 断开 */
    uint32_t t0 = now_ms();
    miot_auth_prepare(&s_auth);
    t3log(2, "ECDH prepare %lums", (unsigned long) (now_ms() - t0));
    miot_t3pro_core_log_heap("after ECDH");

    esp_err_t bt_rc = nimble_port_init();
    if (bt_rc != ESP_OK) {
        t3log(0, "nimble_port_init failed: %s", esp_err_to_name(bt_rc));
        miot_t3pro_core_log_heap("after failed nimble init");
        return;
    }
    miot_t3pro_core_log_heap("after nimble init");
    esp_log_level_set("NimBLE", ESP_LOG_WARN);

    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = NULL;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set(T3PRO_NAME);
    gatt_miot_register_svcs();
    gatt_miot_bind(&s_auth, &s_dev);
    gatt_miot_set_pid(T3PRO_PID);
    gatt_miot_set_mmc_env((float) v_temp / 10.0f, v_hum, v_co2, v_batt);
    ble_att_set_preferred_mtu(247);

    nimble_port_freertos_init(host_task);
    s_inited = true;
}

void miot_t3pro_core_poll(void)
{
    if (!s_inited || !s_synced) return;

    uint32_t t = now_ms();
    miot_auth_poll(&s_auth, t);

    /* 登录成功：把会话密钥塞给设备层，spec 通道才能收发 */
    if (s_auth.logged_in && !s_logged_in) {
        s_logged_in = 1;
        miot_device_set_session_keys(&s_dev, miot_auth_session_keys(&s_auth));
        t3log(2, "*** session established: spec channel ready ***");
        /* 登录后设备只主动发 F0 版本交换（App 的 spec 引擎靠它启动）。
         * 不再紧跟着连推属性/连拍补推：实测那样会和 App 登录后的握手撞车，
         * 撞输的那次 App 直接沉默（页面全 --）；初值由 App 随后的 GET 取，
         * 之后每 5s 推一拍。与 SDK carlight 例程一致。 */
        miot_device_send_version_reply(&s_dev, (uint16_t) (s_dev.tid++));
        s_last_spec = t;
        s_login_ms = t;
        s_rx_base = miot_device_rx_spec_count();
        s_f0_retry = 0;
    }

    if (s_auth.bound != s_was_bound) {
        s_was_bound = s_auth.bound;
        t3log(2, "*** bind state -> %d (did stored, adv switches to registered) ***",
                 s_was_bound);
        build_frame(s_idx);
        adv_refresh();
    }

    if (!gatt_miot_is_connected()) {
        if (adv_window_open(t)) {
            if (t - s_last_adv >= ADV_PERIOD_MS) {
                s_last_adv = t;
                s_idx = (s_idx + 1) % FRAME_SLOTS;
                s_fcnt++;
                if ((s_fcnt % 10) == 0) fcnt_save();
                if (build_frame(s_idx) >= 0) {
                    adv_refresh();
                    ESP_LOGD(TAG, "adv#%d %-13s frame=%dB cnt=%lu",
                             s_idx + 1, k_names[s_idx], s_flen, (unsigned long) s_fcnt);
                }
            } else if (!ble_gap_adv_active()) {
                adv_start();
            }
        } else if (ble_gap_adv_active()) {
            ble_gap_adv_stop();
            t3log(2, "asleep -> adv stopped");
        }
    } else {
        /* 私有服务 ebe0ccc1：手机订阅后每秒推一帧温/湿/电池/CO₂ 实时读数 */
        if (gatt_miot_mmc_subscribed() && t - s_last_mmc_ms >= 1000) {
            s_last_mmc_ms = t;
            gatt_miot_notify_mmc_data();
        }
        if (s_logged_in) {
            /* App 登录后迟迟不发任何 spec 帧（版本交换请求没来）：补发 F0 握手。
             * 实测有几次 App 收了 F0 却沉默一整分钟，补发后能重新拉起；App 一旦
             * 开始发 spec 帧（rx 计数变化）就停止补发。 */
            if (miot_device_rx_spec_count() == s_rx_base && s_f0_retry < 3 &&
                t - s_login_ms >= (uint32_t) (s_f0_retry + 1) * 1500) {
                s_f0_retry++;
                t3log(1, "no spec frame from app after %lums -> resend F0 #%d",
                         (unsigned long) (t - s_login_ms), s_f0_retry);
                miot_device_send_version_reply(&s_dev, (uint16_t) (s_dev.tid++));
            }
            if (t - s_last_spec >= 5000) {
                s_last_spec = t;
                spec_report();
                t3log(2, "spec pushed (%.1fC / %u%% / %uppm / batt %u%%)",
                         (double) v_temp / 10.0, v_hum, v_co2, v_batt);
            }
        }
    }
}

/* 恢复出厂：只擦 t3pro 命名空间（绑定身份）。调用方负责重启。 */
void miot_t3pro_core_factory_reset(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    t3log(1, "factory reset: t3pro namespace erased");
}
