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
#include "joyinside_json_dump.h"

#define AI_WS_BASE_URI              "wss://joyinside.jd.com/soulmate/voiceCall/v4"
#define AI_WS_VERSION               "V2"
#define AI_WS_CONNECT_TIMEOUT_MS    (5 * 1000)
#define AI_WS_BUFFER_SIZE           (16 * 1024)
#define AI_WS_PING_INTERVAL_SEC     15
#define AI_WS_PINGPONG_TIMEOUT_SEC  60
#define AI_WS_ID_LEN                64

static const char *TAG = "ai_ws_client";

static esp_websocket_client_handle_t s_client;

/* 从成功启动到下一个 WebSocket 终止事件期间为 true，用于抑制连接中的重复请求。 */
static volatile bool s_active;

/* 处理 WebSocket 连接、数据及终止事件。 */
static void ws_event_handler(void *args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    /* 按事件类型分发连接、数据和异常状态。 */
    (void)args;
    (void)base;
    esp_websocket_event_data_t *data = (esp_websocket_event_data_t *)event_data;

    switch (event_id) {
    case WEBSOCKET_EVENT_CONNECTED:
        joyinside_log_info(TAG, "WebSocket connected");
        app_event_post(APP_EVT_AI_CLOUD_CONNECTED);
        break;
    case WEBSOCKET_EVENT_DATA:
        /* 会话层累积 TEXT 数据、解析 JSON，并分块处理二进制 TTS 帧。 */
        ai_session_on_ws_data(data);
        break;
    case WEBSOCKET_EVENT_ERROR:
        s_active = false;
        joyinside_log_err(TAG, "WebSocket error: esp_tls=%d mbedtls=%d cert_flags=0x%x",
                 data->error_handle.esp_tls_last_esp_err,
                 data->error_handle.esp_tls_stack_err,
                 data->error_handle.esp_tls_cert_verify_flags);
        /* 堆水位用于区分 TLS、协议和内存耗尽故障。 */
        joyinside_log_err(TAG, "Heap at WS error: int free=%u min=%u largest=%u",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        app_event_post(APP_EVT_AI_CLOUD_ERROR);
        break;
    /* 断开、关闭和结束均表示链路已断，仅上报一次。 */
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

/* 按需创建并配置 WebSocket 客户端。 */
static esp_err_t ws_client_lazy_init(void)
{
    /* 已初始化时直接复用客户端。 */
    if (s_client) {
        return ESP_OK;
    }

    esp_websocket_client_config_t ws_cfg = {
        /* 配置连接、心跳和证书参数。 */
        .task_prio               = APP_TASK_PRIO_WS_CLIENT,
        .task_stack              = APP_TASK_STACK_WS_CLIENT,
        .buffer_size             = AI_WS_BUFFER_SIZE,
        .ping_interval_sec       = AI_WS_PING_INTERVAL_SEC,
        .pingpong_timeout_sec    = AI_WS_PINGPONG_TIMEOUT_SEC,
        .disable_pingpong_discon = false,   /* 保留无 PONG 时断开死链的保护 */
        .disable_auto_reconnect  = true,    /* 由所属模块调度重连，不使用库内重连 */
        .network_timeout_ms      = AI_WS_CONNECT_TIMEOUT_MS,
        .crt_bundle_attach       = esp_crt_bundle_attach,
    };

    /* 创建客户端并注册统一事件处理器。 */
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

/* 使用设备凭据构造本次连接的签名 URI。 */
static char *build_signed_uri(void)
{
    /* 读取并校验 WebSocket 凭据。 */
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
    /* 生成鉴权参数并拼接签名 URI。 */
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

/* 启动 AI 对话 WebSocket 连接。 */
esp_err_t ai_ws_client_connect(void)
{
    /* 初始化客户端并跳过重复连接。 */
    if (ws_client_lazy_init() != ESP_OK) {
        return ESP_FAIL;
    }
    if (esp_websocket_client_is_connected(s_client)) {
        joyinside_log_warn(TAG, "WebSocket already connected");
        s_active = true;
        return ESP_OK;
    }

    char *uri = build_signed_uri();
    /* 生成并设置本次连接的签名地址。 */
    if (!uri) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = esp_websocket_client_set_uri(s_client, uri);
    app_mem_free(uri);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "WebSocket set_uri failed: %s", esp_err_to_name(err));
        return err;
    }

    /* 启动客户端并标记连接活动。 */
    err = esp_websocket_client_start(s_client);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "WebSocket start failed: %s", esp_err_to_name(err));
        return err;
    }

    s_active = true;
    joyinside_log_info(TAG, "WebSocket connecting to %s", AI_WS_BASE_URI);
    return ESP_OK;
}

/* 关闭 AI 对话 WebSocket 连接。 */
esp_err_t ai_ws_client_disconnect(void)
{
    /* 清除活动标记并关闭客户端。 */
    if (!s_client) {
        joyinside_log_warn(TAG, "WebSocket disconnect: no client");
        return ESP_ERR_INVALID_STATE;
    }
    s_active = false;
    return esp_websocket_client_close(s_client, pdMS_TO_TICKS(5));
}

/* 查询 WebSocket 是否已连接。 */
bool ai_ws_client_is_connected(void)
{
    /* 查询 WebSocket 实际连接状态。 */
    return s_client && esp_websocket_client_is_connected(s_client);
}

/* 查询 WebSocket 连接流程是否活动。 */
bool ai_ws_client_is_active(void)
{
    /* 查询连接流程是否处于活动期。 */
    return s_active;
}

#define AI_WS_SEND_TIMEOUT_MS   6000

/* 完整发送一条二进制 WebSocket 消息。 */
esp_err_t ai_ws_client_send_bin(const uint8_t *data, int len)
{
    /* 校验二进制数据和连接状态。 */
    if (!data || len <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!ai_ws_client_is_connected()) {
        return ESP_ERR_INVALID_STATE;
    }
    /* 循环发送直至完整写入或失败。 */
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

/* 完整发送一条文本 WebSocket 消息。 */
esp_err_t ai_ws_client_send_text(const char *text, int len)
{
    /* 校验文本数据和连接状态。 */
    if (!text || len <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!ai_ws_client_is_connected()) {
        return ESP_ERR_INVALID_STATE;
    }
    /* 不记录每秒一次的有声书保活消息。 */
    if (!strstr(text, "AUDIO_BOOK_PING")) {
        joyinside_json_dump(TAG, text);
    }
    /* 循环发送并记录超时或套接字错误。 */
    int sent = 0;
    while (sent < len) {
        int r = esp_websocket_client_send_text(s_client, text + sent, len - sent,
                                               pdMS_TO_TICKS(AI_WS_SEND_TIMEOUT_MS));
        if (r <= 0) {
            /* r==0 表示发送队列满导致超时，r<0 表示套接字错误。 */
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
