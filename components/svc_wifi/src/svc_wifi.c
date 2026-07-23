#include "svc_wifi.h"
#include "app_event.h"

#include <string.h>

#include "esp_log.h"

#include "wifi_manager.h"
#include "svc_dev_info.h"

static const char *TAG = "svc_wifi";

static void on_wifi_event(wifi_manager_event_t evt, void *ctx)
{
    (void)ctx;
    switch (evt) {
        case WIFI_MGR_EVT_GOT_IP:
            ESP_LOGI(TAG, "Wi-Fi: got IP");
            app_event_post(APP_EVT_NET_READY);
            break;
        case WIFI_MGR_EVT_CONNECTED:
            ESP_LOGI(TAG, "Wi-Fi: associated");
            break;
        case WIFI_MGR_EVT_DISCONNECTED:
            ESP_LOGW(TAG, "Wi-Fi: disconnected");
            break;
        case WIFI_MGR_EVT_FAILED:
            ESP_LOGW(TAG, "Wi-Fi: connect failed");
            break;
        case WIFI_MGR_EVT_CONNECTING:
        default:
            break;
    }
}

static void on_connect_start(int event_id, void *ctx)
{
    (void)event_id;
    (void)ctx;
    char ssid[32] = {0};
    char psk[64] = {0};
    if (dev_info_get(KV_SSID, ssid, sizeof(ssid)) != ESP_OK) {
        ESP_LOGW(TAG, "Connect: no stored SSID");
        return;
    }
    bool has_psk = (dev_info_get(KV_PSK, psk, sizeof(psk)) == ESP_OK);
    ESP_LOGI(TAG, "Connect: associating with '%s'", ssid);
    wifi_manager_connect(ssid, has_psk ? psk : NULL);
}

static esp_err_t svc_wifi_init(void *ctx)
{
    if (wifi_manager_init() != JOYINSIDE_OK) {
        ESP_LOGE(TAG, "Init failed: wifi_manager_init error");
        return ESP_FAIL;
    }
    wifi_manager_set_event_cb(on_wifi_event, NULL);
    app_event_subscribe(APP_EVT_WIFI_CONNECT_START, on_connect_start, ctx);
    ESP_LOGI(TAG, "Init 'svc_wifi': wifi manager up");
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
