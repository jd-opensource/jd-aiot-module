#include "ai_ws_client.h"

#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "joyinside_log.h"
#include "esp_heap_caps.h"
#include "esp_crt_bundle.h"
#include "esp_websocket_client.h"

#include "app_event.h"
#include "app_task_prio.h"
#include "app_mem.h"
#include "svc_dev_info.h"
#include "ai_ws_params.h"
#include "ai_session.h"

#define AI_WS_BASE_URI              "wss://joyinside.jd.com/soulmate/voiceCall/v4"
#define AI_WS_VERSION               "V2"
#define AI_WS_CONNECT_TIMEOUT_MS    (5 * 1000)
#define AI_WS_BUFFER_SIZE           (16 * 1024)
#define AI_WS_PING_INTERVAL_SEC     15
#define AI_WS_PINGPONG_TIMEOUT_SEC  60
#define AI_WS_ID_LEN                64

static const char *TAG = "ai_ws_client";

static esp_websocket_client_handle_t s_client;

/* True from a successful start until the next terminal WS event. Owned here (the
   module that owns the client + its event handler) so a "connecting but not yet
   connected" link still debounces duplicate connect requests. */
static volatile bool s_active;

static void ws_event_handler(void *args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)args;
    (void)base;
    esp_websocket_event_data_t *data = (esp_websocket_event_data_t *)event_data;

    switch (event_id) {
    case WEBSOCKET_EVENT_CONNECTED:
        joyinside_log_info(TAG, "WebSocket connected");
        app_event_post(APP_EVT_AI_CLOUD_CONNECTED);
        break;
    case WEBSOCKET_EVENT_DATA:
        /* B2b: session state machine parses the frame (TEXT json / BINARY tts). */
        ai_session_on_ws_data(data);
        break;
    case WEBSOCKET_EVENT_ERROR:
        s_active = false;
        joyinside_log_err(TAG, "WebSocket error: esp_tls=%d mbedtls=%d cert_flags=0x%x",
                 data->error_handle.esp_tls_last_esp_err,
                 data->error_handle.esp_tls_stack_err,
                 data->error_handle.esp_tls_cert_verify_flags);
        /* Heap watermark at the failure edge: separates TLS/protocol faults from
           internal-heap exhaustion/fragmentation (lessons #5/#7). */
        joyinside_log_err(TAG, "Heap at WS error: int free=%u min=%u largest=%u",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        app_event_post(APP_EVT_AI_CLOUD_ERROR);
        break;
    /* DISCONNECTED/CLOSED/FINISH all mean "link is down" — one disconnect report,
       faithful to the reference handler's deliberate fall-through. */
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
    case WEBSOCKET_EVENT_FINISH:
        s_active = false;
        joyinside_log_info(TAG, "WebSocket down (event=%d)", (int)event_id);
        app_event_post(APP_EVT_AI_CLOUD_DISCONNECTED);
        break;
    default:
        break;
    }
}

static esp_err_t ws_client_lazy_init(void)
{
    if (s_client) {
        return ESP_OK;
    }

    esp_websocket_client_config_t ws_cfg = {
        .task_prio               = APP_TASK_PRIO_WS_CLIENT,
        .task_stack              = APP_TASK_STACK_WS_CLIENT,
        .buffer_size             = AI_WS_BUFFER_SIZE,
        .ping_interval_sec       = AI_WS_PING_INTERVAL_SEC,
        .pingpong_timeout_sec    = AI_WS_PINGPONG_TIMEOUT_SEC,
        .disable_pingpong_discon = false,   /* keep the no-PONG dead-link safety net */
        .disable_auto_reconnect  = true,    /* reconnect is scheduled by the owner, not the library */
        .network_timeout_ms      = AI_WS_CONNECT_TIMEOUT_MS,
        .crt_bundle_attach       = esp_crt_bundle_attach,
    };

    s_client = esp_websocket_client_init(&ws_cfg);
    if (!s_client) {
        joyinside_log_err(TAG, "WebSocket client init failed");
        return ESP_FAIL;
    }

    if (esp_websocket_register_events(s_client, WEBSOCKET_EVENT_ANY, ws_event_handler, NULL) != ESP_OK) {
        joyinside_log_err(TAG, "WebSocket event registration failed");
        esp_websocket_client_destroy(s_client);
        s_client = NULL;
        return ESP_FAIL;
    }
    return ESP_OK;
}

static char *build_signed_uri(void)
{
    char ak_id[AI_WS_ID_LEN] = {0};
    char ak_secret[AI_WS_ID_LEN] = {0};
    char botid[AI_WS_ID_LEN] = {0};
    if (dev_info_get(KV_JOYINSIDE_AK_ID, ak_id, sizeof(ak_id)) != ESP_OK ||
        dev_info_get(KV_JOYINSIDE_AK_SECRET, ak_secret, sizeof(ak_secret)) != ESP_OK ||
        dev_info_get(KV_JOYINSIDE_BOTID, botid, sizeof(botid)) != ESP_OK ||
        ak_id[0] == '\0' || ak_secret[0] == '\0' || botid[0] == '\0') {
        joyinside_log_err(TAG, "Missing WS credentials (accessKey/botid)");
        return NULL;
    }

    char access_sign[33] = {0};
    char *params = ai_ws_generate_auth_params(ak_id, ak_secret, botid, AI_WS_VERSION, access_sign);
    if (!params) {
        joyinside_log_err(TAG, "WS auth params generation failed");
        return NULL;
    }

    size_t uri_len = strlen(AI_WS_BASE_URI) + strlen(params) + 1;
    char *uri = (char *)app_mem_alloc(uri_len);
    if (!uri) {
        joyinside_log_err(TAG, "OOM building WS URI");
        app_mem_free(params);
        return NULL;
    }
    snprintf(uri, uri_len, "%s%s", AI_WS_BASE_URI, params);
    app_mem_free(params);
    return uri;
}

esp_err_t ai_ws_client_connect(void)
{
    if (ws_client_lazy_init() != ESP_OK) {
        return ESP_FAIL;
    }
    if (esp_websocket_client_is_connected(s_client)) {
        joyinside_log_warn(TAG, "WebSocket already connected");
        s_active = true;
        return ESP_OK;
    }

    char *uri = build_signed_uri();
    if (!uri) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = esp_websocket_client_set_uri(s_client, uri);
    app_mem_free(uri);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "WebSocket set_uri failed: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_websocket_client_start(s_client);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "WebSocket start failed: %s", esp_err_to_name(err));
        return err;
    }

    s_active = true;
    joyinside_log_info(TAG, "WebSocket connecting to %s", AI_WS_BASE_URI);
    return ESP_OK;
}

esp_err_t ai_ws_client_disconnect(void)
{
    if (!s_client) {
        joyinside_log_warn(TAG, "WebSocket disconnect: no client");
        return ESP_ERR_INVALID_STATE;
    }
    s_active = false;
    return esp_websocket_client_close(s_client, pdMS_TO_TICKS(5));
}

bool ai_ws_client_is_connected(void)
{
    return s_client && esp_websocket_client_is_connected(s_client);
}

bool ai_ws_client_is_active(void)
{
    return s_active;
}

#define AI_WS_SEND_TIMEOUT_MS   6000

esp_err_t ai_ws_client_send_bin(const uint8_t *data, int len)
{
    if (!data || len <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!ai_ws_client_is_connected()) {
        return ESP_ERR_INVALID_STATE;
    }
    int sent = 0;
    while (sent < len) {
        int r = esp_websocket_client_send_bin(s_client, (const char *)data + sent, len - sent,
                                              pdMS_TO_TICKS(AI_WS_SEND_TIMEOUT_MS));
        if (r <= 0) {
            break;
        }
        sent += r;
    }
    if (sent != len) {
        joyinside_log_warn(TAG, "WS send_bin short write %d/%d, drop", sent, len);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t ai_ws_client_send_text(const char *text, int len)
{
    if (!text || len <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!ai_ws_client_is_connected()) {
        return ESP_ERR_INVALID_STATE;
    }
    int sent = 0;
    while (sent < len) {
        int r = esp_websocket_client_send_text(s_client, text + sent, len - sent,
                                               pdMS_TO_TICKS(AI_WS_SEND_TIMEOUT_MS));
        if (r <= 0) {
            /* r==0 : tick timeout (internal send queue full / blocked — common when
               the down-link book stream is hogging the WS task); r<0 : socket error. */
            joyinside_log_warn(TAG, "WS send_text ret=%d at %d/%d (conn=%d)", r, sent, len,
                     ai_ws_client_is_connected());
            break;
        }
        sent += r;
    }
    if (sent != len) {
        return ESP_FAIL;
    }
    return ESP_OK;
}
