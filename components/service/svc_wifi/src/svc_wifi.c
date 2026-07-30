#include "svc_wifi.h"
#include "app_event.h"

#include <stdint.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "joyinside_log.h"
#include "esp_sntp.h"

#include "wifi_manager.h"
#include "svc_dev_info.h"

static const char *TAG = "svc_wifi";

/* SNTP: one active, authoritative time source alongside the passive BLE
   settimeofday / AT TIME_SYNC paths. Clean-room port of the reference ntp.c —
   aliyun pool, 1 h resync, smooth apply. On each successful sync it posts
   APP_EVT_NTP_SYNCED, which svc_at_uart turns into a TIME_SYNC frame to the
   module and iot_timer uses to fire any alarms missed while the clock was unset. */
#define SNTP_SERVER          "ntp4.aliyun.com"
#define SNTP_RESYNC_MS       (3600 * 1000)   /* 1 hour */

static bool s_sntp_started;

static void on_sntp_synced(struct timeval *tv)
{
    if (tv) {
        settimeofday(tv, NULL);
    }
    struct tm tm_now = {0};
    time_t sync_time = tv ? tv->tv_sec : 0;
    localtime_r(&sync_time, &tm_now);
    char buf[32] = {0};
    strftime(buf, sizeof(buf), "%c", &tm_now);
    joyinside_log_info(TAG, "SNTP time synced: %s", buf);
    uint64_t now = (uint64_t)sync_time;
    /* Runs on the SNTP/tcpip task; app_event_post_data is non-blocking. */
    app_event_post_data(APP_EVT_NTP_SYNCED, &now, sizeof(now));
}

static void sntp_start_once(void)
{
    if (s_sntp_started) {
        esp_sntp_restart();   /* re-associated: force a fresh sync */
        return;
    }
    setenv("TZ", "CST-8", 1);
    tzset();
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_set_sync_interval(SNTP_RESYNC_MS);
    esp_sntp_setservername(0, SNTP_SERVER);
    esp_sntp_set_time_sync_notification_cb(on_sntp_synced);
    esp_sntp_set_sync_mode(SNTP_SYNC_MODE_SMOOTH);
    esp_sntp_init();
    s_sntp_started = true;
    joyinside_log_info(TAG, "SNTP started (server=%s)", SNTP_SERVER);
}

static void on_wifi_event(wifi_manager_event_t evt, void *ctx)
{
    (void)ctx;
    switch (evt) {
        case WIFI_MGR_EVT_GOT_IP:
            joyinside_log_info(TAG, "Wi-Fi: got IP");
            sntp_start_once();
            app_event_post(APP_EVT_NET_READY);
            break;
        case WIFI_MGR_EVT_CONNECTED:
            joyinside_log_info(TAG, "Wi-Fi: associated");
            break;
        case WIFI_MGR_EVT_DISCONNECTED:
            joyinside_log_warn(TAG, "Wi-Fi: disconnected");
            break;
        case WIFI_MGR_EVT_FAILED:
            joyinside_log_warn(TAG, "Wi-Fi: connect failed");
            break;
        case WIFI_MGR_EVT_CONNECTING:
        default:
            break;
    }
}

static void on_connect_start(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;
    /* Guard against a repeat WIFI_CONNECT_START: if we're already mid-association
       or hold an IP, leave the link alone. Mirrors the legacy wifi_connect_start
       early-return — and closes a real gap: wifi_manager_connect() would otherwise
       esp_wifi_disconnect() a live link on a redundant post and trigger a churn
       reconnect. */
    if (wifi_manager_is_connected() || wifi_manager_is_connecting()) {
        return;
    }
    char ssid[32] = {0};
    char psk[64] = {0};
    if (dev_info_get(KV_SSID, ssid, sizeof(ssid)) != ESP_OK) {
        joyinside_log_warn(TAG, "Connect: no stored SSID");
        return;
    }
    bool has_psk = (dev_info_get(KV_PSK, psk, sizeof(psk)) == ESP_OK);
    joyinside_log_info(TAG, "Connect: associating with '%s'", ssid);
    wifi_manager_connect(ssid, has_psk ? psk : NULL);
}

static esp_err_t svc_wifi_init(void *ctx)
{
    if (wifi_manager_init() != JOYINSIDE_OK) {
        joyinside_log_err(TAG, "Init failed: wifi_manager_init error");
        return ESP_FAIL;
    }
    wifi_manager_set_event_cb(on_wifi_event, NULL);
    app_event_subscribe(APP_EVT_WIFI_CONNECT_START, on_connect_start, ctx);
    joyinside_log_info(TAG, "Init 'svc_wifi': wifi manager up");
    return ESP_OK;
}

static const app_service_t s_service = {
    .name = "svc_wifi",
    .init = svc_wifi_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

const app_service_t *svc_wifi_service(void)
{
    return &s_service;
}
