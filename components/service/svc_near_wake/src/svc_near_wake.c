/*
 * svc_near_wake.c — nearest-wake arbitration service.
 *
 * Gates APP_EVT_WAKEUP through the v1.6.0-compatible proximity arbitration:
 * broadcast the fitted wake energy over UDP multicast (and BLE when the
 * nimble host is up), wait the detect window, and only the winner re-posts
 * APP_EVT_NEAR_WAKE_WIN which ai_cloud consumes exactly like the old wake
 * event. Losers stay silent. Bypasses (feature off / no WiFi / no US673 RMS)
 * pass through immediately so behaviour matches the pre-feature firmware.
 */

#include "svc_near_wake.h"

#include <string.h>

#include "app_event.h"
#include "joyinside_log.h"

#include "drv_us673.h"
#include "svc_dev_info.h"
#include "wifi_manager.h"
#include "svc_ble.h"

#include "prox_wakeup_udp.h"
#include "prox_wakeup_ble.h"

static const char *TAG = "svc_near_wake";

#ifdef CONFIG_NEAR_WAKE_ENABLE_DEFAULT
#define NEAR_WAKE_DEFAULT_ENABLED 1
#else
#define NEAR_WAKE_DEFAULT_ENABLED 0
#endif

static bool s_enabled = NEAR_WAKE_DEFAULT_ENABLED;
static bool s_det_pending;   /* an arbitration window is open; drop concurrent wakes */

/* ── Wake-energy fit (colleague-compatible) ─────────────────────────────────
 * fitted = k * rms + b  — maps the US673 raw normalized RMS (0..1) into the
 * same "distance" domain the v1.6.0 fleet broadcasts, so cross-product
 * comparison stays meaningful. Params come from NVS (same key names as the
 * colleague's KV, so the shared calibration tooling can write them):
 *   "func_type" : 1 = linear (only linear is implemented)
 *   "param1"    : int32 slope k
 *   "param2"    : int32 offset b, x100 fixed point
 *   "param3"    : reserved (parabola, unsupported)
 * Defaults are the S3_2 calibration result (2026-08, 采集数据2 大房间):
 * calibration tool gave y = 1.95x − 1881.38 (x100000 domain, product -> S3
 * bare board); merged with the colleague S3->P5 baseline (62000, −523.10):
 *   fitted = 62000×(1.95×rms − 0.0188138) − 523.1
 *          = 120900×rms − 1689.56
 * NVS overrides still win when the calibration service writes param1/param2.
 */
#define RMS_FIT_LINEAR       1
#define RMS_FIT_DEFAULT_K    120900
#define RMS_FIT_DEFAULT_B    (-168956)  /* x100 fixed point: -1689.56 */

static int32_t s_fit_k = RMS_FIT_DEFAULT_K;
static int32_t s_fit_b = RMS_FIT_DEFAULT_B;

static void load_fit_params(void)
{
    /* 从持久化配置加载 RMS 拟合参数，缺失时使用默认值。 */
    int32_t v;

    if (dev_info_get(KV_RMS_PARAM1, (char *)&s_fit_k, sizeof(s_fit_k)) != ESP_OK) {
        s_fit_k = RMS_FIT_DEFAULT_K;
    }
    if (dev_info_get(KV_RMS_PARAM2, (char *)&v, sizeof(v)) == ESP_OK) {
        s_fit_b = v;
    } else {
        s_fit_b = RMS_FIT_DEFAULT_B;
    }
    joyinside_log_info(TAG, "RMS fit params: k=%d b=%d", (int)s_fit_k, (int)s_fit_b);
}

esp_err_t svc_near_wake_set_rms_params(uint8_t type, int32_t param1,
                                       int32_t param2, int32_t param3)
{
    /* 校验并持久化线性 RMS 拟合参数。 */
    if (type != RMS_FIT_LINEAR) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (dev_info_set(KV_RMS_FUNC_TYPE, &type, sizeof(type)) != ESP_OK ||
        dev_info_set(KV_RMS_PARAM1, &param1, sizeof(param1)) != ESP_OK ||
        dev_info_set(KV_RMS_PARAM2, &param2, sizeof(param2)) != ESP_OK ||
        dev_info_set(KV_RMS_PARAM3, &param3, sizeof(param3)) != ESP_OK) {
        return ESP_FAIL;
    }

    s_fit_k = param1;
    s_fit_b = param2;
    joyinside_log_info(TAG, "RMS params updated: type=%u p1=%d p2=%d p3=%d",
                       type, (int)param1, (int)param2, (int)param3);
    return ESP_OK;
}

static float fit_rms(float rms)
{
    /* 将原始 RMS 映射到跨设备比较域。 */
    return (float)s_fit_k * rms + (float)s_fit_b / 100.0f;
}

static void post_near_wake_win(void)
{
    /* 投递近场唤醒胜出事件，失败时释放唤醒状态。 */
    if (app_event_post(APP_EVT_NEAR_WAKE_WIN) != ESP_OK) {
        drv_us673_wake_acknowledge();
        joyinside_log_warn(TAG, "Near-wake event dropped");
    }
}

/* ── Arbitration result (timer context; must stay non-blocking) ──────────── */
static void on_det_result(bool need_wakeup)
{
    /* 首个通道结果结束本轮仲裁，并决定是否响应唤醒。 */
    if (!s_det_pending) {
        /* UDP 或 BLE 另一通道已完成本轮决策。 */
        return;
    }
    s_det_pending = false;
    (void)prox_wakeup_ble_stop();

    if (need_wakeup) {
        joyinside_log_info(TAG, "Arbitration won: this device is the nearest, respond");
        post_near_wake_win();
    } else {
        drv_us673_wake_acknowledge();
        joyinside_log_info(TAG, "Arbitration lost: another device is nearer, stay silent");
    }
}

/* ── Wake gate (event-pump task) ─────────────────────────────────────────── */
static void on_wakeup(const app_event_t *evt, void *ctx)
{
    /* 根据开关、网络和 RMS 条件决定直通或启动近场仲裁。 */
    (void)evt;
    (void)ctx;

    /* 不满足仲裁条件时保持旧固件的直接响应行为。 */
    if (!s_enabled) {
        post_near_wake_win();
        return;
    }
    if (s_det_pending) {
        joyinside_log_info(TAG, "Arbitration already in progress; drop concurrent wake");
        return;
    }
    if (!wifi_manager_is_connected()) {
        joyinside_log_info(TAG, "WiFi down: skip arbitration, respond directly");
        post_near_wake_win();
        return;
    }

    float rms = 0.0f;
    if (!drv_us673_get_last_wake_rms(&rms) || rms <= 0.0f) {
        /* 旧版 US673 无 RMS 负载，无法参与仲裁。 */
        joyinside_log_warn(TAG, "No US673 wake RMS; skip arbitration, respond directly");
        post_near_wake_win();
        return;
    }

    float fitted = fit_rms(rms);
    joyinside_log_info(TAG, "Wake: us673 rms=%.4f fitted=%.1f", (double)rms, (double)fitted);

    /* UDP 多播通道启动成功返回非负值，失败时直接响应。 */
    prox_wakeup_udp_set_local_rms(PROX_DEV_TYPE_S3_2, true, fitted);
    if (prox_wakeup_udp_start_det_window(on_det_result) < 0) {
        joyinside_log_warn(TAG, "UDP arbitration start failed; respond directly");
        post_near_wake_win();
        return;
    }
    s_det_pending = true;

    /* BLE 通道仅在未配网占用时参与，失败不影响 UDP 仲裁。 */
    if (!svc_ble_is_provisioning() && prox_wakeup_ble_start() == 0) {
        prox_wakeup_ble_set_local_volume(PROX_VOL_UNIT_TYPE_100, PROX_DEV_TYPE_S3_2, true, fitted);
        (void)prox_wakeup_ble_start_det_window(on_det_result);
    }
}

/* ── Feature switch (compile-time only; no runtime entry) ────────────────── */
static esp_err_t svc_near_wake_init(void *ctx)
{
    /* 加载拟合参数并初始化 UDP、BLE 仲裁通道。 */
    (void)ctx;

    load_fit_params();

    if (prox_wakeup_udp_init() != 0) {
        joyinside_log_err(TAG, "UDP arbitration init failed");
        return ESP_FAIL;
    }
    (void)prox_wakeup_ble_init();

    app_event_subscribe(APP_EVT_WAKEUP, on_wakeup, NULL);

    joyinside_log_info(TAG, "Init 'svc_near_wake': %s", s_enabled ? "enabled" : "disabled");
    return ESP_OK;
}

static esp_err_t svc_near_wake_deinit(void *ctx)
{
    /* 停止 BLE 仲裁并释放 UDP 通道。 */
    (void)ctx;
    (void)prox_wakeup_ble_stop();
    (void)prox_wakeup_udp_deinit();
    return ESP_OK;
}

static const app_service_t s_service = {
    .name = "svc_near_wake",
    .init = svc_near_wake_init,
    .start = NULL,
    .stop = NULL,
    .deinit = svc_near_wake_deinit,
    .ctx = NULL,
};

const app_service_t *svc_near_wake_service(void)
{
    /* 返回近场唤醒服务注册信息。 */
    return &s_service;
}
