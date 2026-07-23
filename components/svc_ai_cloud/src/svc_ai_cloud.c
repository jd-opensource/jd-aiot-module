#include "svc_ai_cloud.h"

#include <stdbool.h>

#include "esp_log.h"

#include "app_event.h"
#include "app_task.h"
#include "app_task_prio.h"
#include "ai_auth.h"
#include "ai_ws_client.h"

static const char *TAG = "svc_ai_cloud";

static volatile bool s_connecting;

static void connect_task(void *arg)
{
    (void)arg;

    if (ai_auth_ensure_botid() != ESP_OK) {
        ESP_LOGE(TAG, "botid provisioning failed; AI cloud connect aborted");
        app_event_post(APP_EVT_AI_CLOUD_ERROR);
        goto done;
    }

    if (ai_ws_client_connect() != ESP_OK) {
        ESP_LOGE(TAG, "AI cloud WebSocket connect failed");
        app_event_post(APP_EVT_AI_CLOUD_ERROR);
        goto done;
    }
    /* CONNECTED / DISCONNECTED / ERROR now flow from the WS event handler. */

done:
    s_connecting = false;
    vTaskDelete(NULL);
}

static void on_cloud_connect(int event_id, void *ctx)
{
    (void)event_id;
    (void)ctx;

    /* Debounce. s_connecting covers the pre-start window (spawn .. WS start,
       incl. the blocking ensure_botid); ai_ws_client_is_active() covers from a
       successful start until the link's next terminal event. Their union leaves
       no gap, so a repeated CLOUD_CONNECT (e.g. a future reconnect scheduler)
       never spawns a duplicate connect or re-starts an in-flight client. This
       handler runs on the single event-pump task, so the flag needs no lock. */
    if (ai_ws_client_is_active() || s_connecting) {
        ESP_LOGW(TAG, "AI cloud connect ignored: already connected/connecting");
        return;
    }
    s_connecting = true;

    const app_task_spec_t spec = {
        .name        = "ai_ws_conn",
        .fn          = connect_task,
        .stack_bytes = APP_TASK_STACK_WS_CONNECT,
        .priority    = APP_TASK_PRIO_WS_CLIENT,
        .core_id     = APP_TASK_CORE_ANY,
        .caps        = 0,
    };
    if (app_task_create(&spec, NULL, NULL) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to spawn AI cloud connect task");
        s_connecting = false;
    }
}

static esp_err_t svc_ai_cloud_init(void *ctx)
{
    esp_err_t err = app_event_subscribe(APP_EVT_CLOUD_CONNECT, on_cloud_connect, ctx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to subscribe APP_EVT_CLOUD_CONNECT: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "Init 'svc_ai_cloud': auth + WebSocket connect wired");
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
