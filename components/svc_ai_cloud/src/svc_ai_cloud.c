#include "svc_ai_cloud.h"
#include "app_event.h"

#include "esp_log.h"

static const char *TAG = "svc_ai_cloud";

static void on_cloud_connect(int event_id, void *ctx)
{
    (void)event_id;
    (void)ctx;
    /* Work order (B-layer): HMAC signature -> POST /auth/getToken -> POST
       /device/register (botid) -> open WebSocket -> run the session state
       machine and the drv_us673 record uplink. Until then this is a no-op:
       the state machine stays at CLOUD_NOT_CONNECTED, reflecting reality
       rather than posting a fake APP_EVT_AI_CLOUD_CONNECTED. */
    ESP_LOGW(TAG, "Cloud connect requested: AI cloud (auth/WS/session) not yet implemented");
}

static esp_err_t svc_ai_cloud_init(void *ctx)
{
    app_event_subscribe(APP_EVT_CLOUD_CONNECT, on_cloud_connect, ctx);
    ESP_LOGI(TAG, "Init 'svc_ai_cloud': skeleton subscribed (auth/WS pending)");
    return ESP_OK;
}

static const app_service_t s_service = {
    .name = "svc_ai_cloud",
    .init = svc_ai_cloud_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

const app_service_t *svc_ai_cloud_service(void)
{
    return &s_service;
}
