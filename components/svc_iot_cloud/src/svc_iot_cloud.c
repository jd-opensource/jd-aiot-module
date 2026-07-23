#include "svc_iot_cloud.h"
#include "app_event.h"

#include "esp_log.h"

static const char *TAG = "svc_iot_cloud";

static void on_cloud_connect(int event_id, void *ctx)
{
    (void)event_id;
    (void)ctx;
    /* Work order (B-layer): xcp_client connect -> object-model property/event
       registration -> OTA/timer/resource handlers. Until then this is a no-op:
       no fake APP_EVT_IOT_CLOUD_CONNECTED is posted. */
    ESP_LOGW(TAG, "Cloud connect requested: IoT cloud (xcp_client/object-model) not yet implemented");
}

static esp_err_t svc_iot_cloud_init(void *ctx)
{
    app_event_subscribe(APP_EVT_CLOUD_CONNECT, on_cloud_connect, ctx);
    ESP_LOGI(TAG, "Init 'svc_iot_cloud': skeleton subscribed (xcp_client pending)");
    return ESP_OK;
}

static const app_service_t s_service = {
    .name = "svc_iot_cloud",
    .init = svc_iot_cloud_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

const app_service_t *svc_iot_cloud_service(void)
{
    return &s_service;
}
