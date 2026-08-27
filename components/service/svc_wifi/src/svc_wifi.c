#include "svc_wifi.h"
#include "app_event.h"

#include <stdint.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "joyinside_log.h"
#include "joyinside_time.h"
#include "esp_sntp.h"

#include "wifi_manager.h"
#include "svc_dev_info.h"

static const char *TAG = "svc_wifi";

/* SNTP: the active time source (alongside passive BLE settimeofday / AT
   TIME_SYNC). On each sync posts APP_EVT_NTP_SYNCED. */
#define SNTP_SERVER          "ntp4.aliyun.com"
#define SNTP_RESYNC_MS       (3600 * 1000)   /* 1 hour */

static bool s_sntp_started;

static void on_sntp_synced(struct timeval *tv)
{
    /* 应用同步时间并通过事件总线通知系统。 */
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
    /* SNTP 任务中仅投递非阻塞事件。 */
    app_event_post_data(APP_EVT_NTP_SYNCED, &now, sizeof(now));
}

static void sntp_start_once(void)
{
    /* 首次初始化 SNTP，重连时仅触发重新同步。 */
    if (s_sntp_started) {
        esp_sntp_restart();   /* Wi-Fi 重连后强制重新同步 */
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
    /* 将 Wi-Fi 状态变化转换为日志和应用事件。 */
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
            app_event_post(APP_EVT_WIFI_NOT_READY);
            break;
        case WIFI_MGR_EVT_FAILED:
            joyinside_log_warn(TAG, "Wi-Fi: connect failed");
            app_event_post(APP_EVT_WIFI_NOT_READY);
            break;
        case WIFI_MGR_EVT_CONNECTING:
            app_event_post(APP_EVT_WIFI_NOT_READY);
            break;
        default:
            break;
    }
}

static void on_iot_cloud_connected(const app_event_t *evt, void *ctx)
{
    /* 控制云恢复后在本地时间无效时重启同步。 */
    (void)evt;
    (void)ctx;
    if (s_sntp_started && !joyinside_time_is_valid()) {
        joyinside_log_info(TAG, "Control cloud restored, restarting SNTP");
        esp_sntp_restart();
    }
}

static void on_connect_start(const app_event_t *evt, void *ctx)
{
    /* 使用持久化凭据发起连接，已有连接流程时忽略重复事件。 */
    (void)evt;
    (void)ctx;
    if (wifi_manager_is_connected()) {
        app_event_post(APP_EVT_NET_READY);
        return;
    }
    if (wifi_manager_is_connecting()) {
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
    esp_err_t err = wifi_manager_connect(ssid, has_psk ? psk : NULL);
    if (err != ESP_OK) {
        joyinside_log_warn(TAG, "Connect: start failed: %s", esp_err_to_name(err));
        app_event_post(APP_EVT_WIFI_NOT_READY);
    }
}

static esp_err_t svc_wifi_init(void *ctx)
{
    /* 初始化 Wi-Fi 管理器并订阅联网事件。 */
    if (wifi_manager_init() != ESP_OK) {
        joyinside_log_err(TAG, "Init failed: wifi_manager_init error");
        return ESP_FAIL;
    }
    wifi_manager_set_event_cb(on_wifi_event, NULL);
    app_event_subscribe(APP_EVT_WIFI_CONNECT_START, on_connect_start, ctx);
    app_event_subscribe(APP_EVT_IOT_CLOUD_CONNECTED, on_iot_cloud_connected, ctx);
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
    /* 返回 Wi-Fi 服务注册信息。 */
    return &s_service;
}
