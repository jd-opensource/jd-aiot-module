/* ========================= ai_ws_client 框架卡 =========================
 * 职责：云端对话 WebSocket 的建链、发送与事件上报。
 *
 *   来源（入口 2）                                      去向（出口 3）
 * ① ai_cloud ─► ai_ws_client_connect ─► 签名 URI ─► 启动客户端 ─► 云端 wss
 * ② 应用 ────► ai_ws_client_send_bin / send_text ─────────────► 云端 wss
 * ③ 云端事件 ─► ws_event_handler ─► ws_handle_xxx ─┬─► app_event（连接/错误/断开）
 *                                                  └─► ai_session_on_ws_data（收到数据）
 *
 * [前置条件] Flash 中有访问密钥标识、访问密钥与 botid；客户端已由 ws_client_lazy_init 建好
 * 时序：读凭据 → 生成鉴权参数 → 设置 URI → 启动 → 事件分发 → 上报 app_event
 * 文件职责：ai_ws_client.c 客户端建链、收发与事件分发
 * ====================================================================== */

#include "ai_ws_client.h"

#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "joyinside_log.h"
#include "esp_heap_caps.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_websocket_client.h"

#include "app_event.h"
#include "app_task_prio.h"
#include "app_mem.h"
#include "svc_dev_info.h"
#include "ai_ws_params.h"
#include "ai_session.h"
#include "joyinside_json_dump.h"

#define AI_WS_BASE_URI             "wss://joyinside.jd.com/soulmate/voiceCall/v4"
#define AI_WS_VERSION              "V2"
#define AI_WS_CONNECT_TIMEOUT_MS   (5 * 1000)
#define AI_WS_BUFFER_SIZE          (16 * 1024)
#define AI_WS_PING_INTERVAL_SEC    15
#define AI_WS_PINGPONG_TIMEOUT_SEC 60
#define AI_WS_ID_LEN               64
/* 下行数据断流达到该时长才打印一行，用于观察掉线前的恶化过程。 */
#define AI_WS_RX_GAP_LOG_MS        1000
/* 单次发送的最长等待毫秒数。 */
#define AI_WS_SEND_TIMEOUT_MS      6000
/* HMAC-MD5 签名缓冲区的字节数，32 个十六进制字符加结尾 NUL。 */
#define AI_WS_SIGN_LEN             33

/* WebSocket 日志标签。 */
static const char *TAG = "ai_ws_client";

/* WebSocket 客户端句柄。 */
static esp_websocket_client_handle_t s_client;

/* 连接请求已启动且尚未终止时为 true，用于抑制重复请求。 */
static volatile bool s_active;

/* 本次连接最近一次收到业务字节的时刻（us），0 表示尚未收到，用于计算断流时长。 */
static volatile int64_t s_last_rx_us;

/* 本次连接收到的非空业务数据事件数与字节数，用于判断掉线前数据是否已经进不来。 */
static uint32_t s_rx_frames;
static uint32_t s_rx_bytes;

/* 最近一次发起连接的时刻（us），用于统计建链耗时。 */
static int64_t s_connect_us;

/* 本次掉线的诊断是否已打印，避免断开、关闭和结束事件重复打印。 */
static bool s_down_diag_logged;

/* 签名 WebSocket URI 所需的设备凭据。 */
typedef struct
{
    char ak_id[AI_WS_ID_LEN];      /* 访问密钥标识 */
    char ak_secret[AI_WS_ID_LEN];  /* 访问密钥 */
    char botid[AI_WS_ID_LEN];      /* 机器人标识 */
} ws_credential_t;

/* 收到云端事件时按事件类型分发。 */
static void ws_event_handler(void *args, esp_event_base_t base, int32_t event_id, void *event_data);

/* 读取签名所需的设备凭据，任一缺失时返回 false。 */
static bool ws_read_credentials(ws_credential_t *cred)
{
    memset(cred, 0, sizeof(*cred));

    /* 任一凭据读取失败，或任一凭据为空时无法签名。 */
    if (dev_info_get(KV_JOYINSIDE_AK_ID, cred->ak_id, sizeof(cred->ak_id)) != ESP_OK ||
        dev_info_get(KV_JOYINSIDE_AK_SECRET, cred->ak_secret, sizeof(cred->ak_secret)) != ESP_OK ||
        dev_info_get(KV_JOYINSIDE_BOTID, cred->botid, sizeof(cred->botid)) != ESP_OK ||
        cred->ak_id[0] == '\0' || cred->ak_secret[0] == '\0' || cred->botid[0] == '\0')
    {
        joyinside_log_err(TAG, "Missing WS credentials (accessKey/botid)");
        return false;
    }
    return true;
}

/* 把鉴权参数拼到 WebSocket 基础地址后面。 */
static char *ws_join_uri(const char *params)
{
    /* 完整 URI 所需字节数，包含结尾 NUL。 */
    size_t uri_len = strlen(AI_WS_BASE_URI) + strlen(params) + 1;

    /* 本次连接使用的完整签名 URI。 */
    char *uri = (char *)app_mem_alloc(uri_len);

    /* URI 缓冲区分配失败时返回空指针，由调用方释放鉴权参数。 */
    if (!uri)
    {
        joyinside_log_err(TAG, "OOM building WS URI");
        return NULL;
    }

    snprintf(uri, uri_len, "%s%s", AI_WS_BASE_URI, params);
    return uri;
}

/* 使用设备凭据构造签名 WebSocket URI。 */
static char *ws_build_signed_uri(void)
{
    /* 第 1 步：读取设备凭据。 */
    ws_credential_t cred;
    if (!ws_read_credentials(&cred))
    {
        return NULL;
    }

    /* 第 2 步：生成签名与鉴权参数。 */
    char access_sign[AI_WS_SIGN_LEN] =
    {
        0
    };
    char *params = ai_ws_generate_auth_params(cred.ak_id,
                                              cred.ak_secret,
                                              cred.botid,
                                              AI_WS_VERSION,
                                              access_sign);

    /* 鉴权参数生成失败时无法建立连接。 */
    if (!params)
    {
        joyinside_log_err(TAG, "WS auth params generation failed");
        return NULL;
    }

    /* 第 3 步：拼成完整 URI，并释放鉴权参数。 */
    char *uri = ws_join_uri(params);
    app_mem_free(params);
    return uri;
}

/* 创建并配置 WebSocket 客户端，注册事件处理。 */
static esp_err_t ws_client_create(void)
{
    /* WebSocket 客户端运行参数。 */
    esp_websocket_client_config_t ws_cfg =
    {
        .task_prio               = APP_TASK_PRIO_WS_CLIENT,
        .task_stack              = APP_TASK_STACK_WS_CLIENT,
        .buffer_size             = AI_WS_BUFFER_SIZE,
        .ping_interval_sec       = AI_WS_PING_INTERVAL_SEC,
        .pingpong_timeout_sec    = AI_WS_PINGPONG_TIMEOUT_SEC,
        .disable_pingpong_discon = false,   /* 无 PONG 时断开死链。 */
        .disable_auto_reconnect  = true,    /* 由业务层调度重连。 */
        .network_timeout_ms      = AI_WS_CONNECT_TIMEOUT_MS,
        .crt_bundle_attach       = esp_crt_bundle_attach,
    };

    s_client = esp_websocket_client_init(&ws_cfg);

    /* 客户端创建失败时结束初始化。 */
    if (!s_client)
    {
        joyinside_log_err(TAG, "WebSocket client init failed");
        return ESP_FAIL;
    }

    /* 事件注册失败时销毁无事件处理能力的客户端。 */
    if (esp_websocket_register_events(s_client, WEBSOCKET_EVENT_ANY, ws_event_handler, NULL) != ESP_OK)
    {
        joyinside_log_err(TAG, "WebSocket event registration failed");
        esp_websocket_client_destroy(s_client);
        s_client = NULL;
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* 按需创建并配置 WebSocket 客户端。 */
static esp_err_t ws_client_lazy_init(void)
{
    /* 客户端已存在时直接复用。 */
    if (s_client)
    {
        return ESP_OK;
    }
    return ws_client_create();
}

/* 用签名 URI 设置地址并启动客户端。 */
static esp_err_t ws_client_start(char *uri)
{
    /* 设置 URI 或启动客户端时的错误码。 */
    esp_err_t err = esp_websocket_client_set_uri(s_client, uri);
    app_mem_free(uri);

    /* URI 设置失败时返回底层错误码。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "WebSocket set_uri failed: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_websocket_client_start(s_client);

    /* 客户端启动失败时返回底层错误码。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "WebSocket start failed: %s", esp_err_to_name(err));
    }
    return err;
}

/* 读取当前 AP 的信号强度，未连接或读取失败返回 0。 */
static int ws_read_rssi(void)
{
    wifi_ap_record_t ap = {0};

    /* 未连上 AP 时拿不到信号强度。 */
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK)
    {
        return 0;
    }
    return ap.rssi;
}

/* 本次连接已存活时长（毫秒），尚未发起连接时返回 -1。 */
static int64_t ws_uptime_ms(void)
{
    /* 没有发起过连接就没有存活时长。 */
    if (s_connect_us <= 0)
    {
        return -1;
    }
    return (esp_timer_get_time() - s_connect_us) / 1000;
}

/* 复位一次连接的收包统计，重新发起连接和连接成功时调用。 */
static void ws_diag_reset(void)
{
    s_last_rx_us = 0;
    s_rx_frames = 0;
    s_rx_bytes = 0;
    s_down_diag_logged = false;
}

/**
 * @brief 记录实际收到的业务数据，收包间隔达到阈值时打印诊断。
 * @param data 当前 WS 数据事件，提供操作码和本次收到的字节数。
 */
static void ws_track_rx(const esp_websocket_event_data_t *data)
{
    /* 本次收到数据的时刻，用于和上次收包比较。 */
    int64_t now_us = esp_timer_get_time();

    /* 零字节事件没有收包进展，PING/PONG 属于心跳，均不刷新业务数据统计。 */
    if (data->data_len <= 0 || data->op_code == 0x09 || data->op_code == 0x0A)
    {
        return;
    }
    /* 本次连接此前收过数据，才能算出断流时长。 */
    if (s_last_rx_us > 0)
    {
        /* 距上次收包的断流时长，单位毫秒。 */
        int64_t gap_ms = (now_us - s_last_rx_us) / 1000;
        /* 仅记录达到诊断阈值的收包间隔，避免正常连续收包刷屏。 */
        if (gap_ms >= AI_WS_RX_GAP_LOG_MS)
        {
            joyinside_log_warn(TAG, "WS rx gap %lld ms (frames=%u bytes=%u rssi=%d)",
                               gap_ms, (unsigned)s_rx_frames, (unsigned)s_rx_bytes, ws_read_rssi());
        }
    }
    s_last_rx_us = now_us;
    s_rx_frames++;
    s_rx_bytes += (uint32_t)data->data_len;
}

/**
 * @brief 在链路终止事件中打印一次掉线诊断，仅读取库已填充的传输错误字段。
 * @param event_id 当前链路终止事件编号。
 * @param data 当前事件数据，可为空；仅 TCP 传输错误类型含有效 TLS 和 socket 错误码。
 */
static void ws_log_down_diag(int32_t event_id, const esp_websocket_event_data_t *data)
{
    /* 同一次掉线会连续收到多个事件，只打印第一份。 */
    if (s_down_diag_logged)
    {
        return;
    }
    s_down_diag_logged = true;

    /* 掉线前距上次收到业务数据的时长，本次连接没收到过数据时保持 -1。 */
    int64_t gap_ms = -1;
    /* 本次连接收过业务数据时才能计算间隔，否则保留 -1。 */
    if (s_last_rx_us > 0)
    {
        gap_ms = (esp_timer_get_time() - s_last_rx_us) / 1000;
    }
    /* 有效的传输错误快照，无传输错误时各错误码为 0。 */
    esp_websocket_error_codes_t errors =
    {
        0
    };
    /* 事件数据存在且错误类型为 TCP 传输错误时，库才会填充 TLS 和 socket 错误字段。 */
    if (data != NULL && data->error_handle.error_type == WEBSOCKET_ERROR_TYPE_TCP_TRANSPORT)
    {
        errors = data->error_handle;
    }

    joyinside_log_err(TAG, "WS down diag: evt=%d up=%lld ms gap=%lld ms frames=%u bytes=%u"
                      " rssi=%d errno=%d esp_tls=%d tls=0x%x cert_flags=0x%x conn=%d",
                      (int)event_id, ws_uptime_ms(), gap_ms, (unsigned)s_rx_frames,
                      (unsigned)s_rx_bytes, ws_read_rssi(), errors.esp_transport_sock_errno,
                      errors.esp_tls_last_esp_err, errors.esp_tls_stack_err, errors.esp_tls_cert_verify_flags,
                      (int)(s_client && esp_websocket_client_is_connected(s_client)));
}

/* 连接建立时通知业务层。 */
static void ws_handle_connected(void)
{
    joyinside_log_info(TAG, "WebSocket connected (rssi=%d connect=%lld ms)",
                       ws_read_rssi(), ws_uptime_ms());
    ws_diag_reset();
    /* 新连接从干净的帧缓冲开始，丢掉上一条链路可能残留的半条 JSON。 */
    ai_session_reset_frame_buffer();
    app_event_post(APP_EVT_AI_CLOUD_CONNECTED);
}

/* 记录下行收包后把数据交给会话层处理。 */
static void ws_handle_data(esp_websocket_event_data_t *data)
{
    ws_track_rx(data);
    ai_session_on_ws_data(data);
}

/**
 * @brief 链路出错时记录库的错误文本与堆水位，并通知业务层。
 * @param data 当前 ERROR 事件，提供错误文本及长度。
 */
static void ws_handle_error(esp_websocket_event_data_t *data)
{
    s_active = false;
    /* ERROR 提供错误文本；TLS 字段等库在 DISCONNECTED 中填充后再汇总。 */
    joyinside_log_err(TAG, "WebSocket error: %.*s", data->data_len, data->data_ptr);
    joyinside_log_err(TAG, "Heap at WS error: int free=%u min=%u largest=%u",
                      (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                      (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    app_event_post(APP_EVT_AI_CLOUD_ERROR);
}

/* 断开、关闭或结束时结束活动期并通知业务层。 */
static void ws_handle_down(int32_t event_id, const esp_websocket_event_data_t *data)
{
    s_active = false;
    joyinside_log_info(TAG, "WebSocket down (event=%d)", (int)event_id);
    ws_log_down_diag(event_id, data);
    /* 断链时丢掉残留的半条 JSON，重连后从干净缓冲开始。 */
    ai_session_reset_frame_buffer();
    app_event_post(APP_EVT_AI_CLOUD_DISCONNECTED);
}

/**
 * @brief 处理 WebSocket 连接、数据和终止事件。
 * @param[in] args 注册处理器时传入的上下文，本实现不使用。
 * @param[in] base WebSocket 事件基类，本实现不使用。
 * @param[in] event_id WebSocket 事件编号。
 * @param[in] event_data WebSocket 事件数据。
 * @return 无返回值。
 */
static void ws_event_handler(void *args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)args;
    (void)base;

    /* 当前 WebSocket 事件的详细数据。 */
    esp_websocket_event_data_t *data = (esp_websocket_event_data_t *)event_data;

    /* 按事件类型分发链路状态或载荷。 */
    switch (event_id)
    {
    /* 连接建立时通知业务层。 */
    case WEBSOCKET_EVENT_CONNECTED:
        ws_handle_connected();
        break;
    /* 收到数据时交给会话层处理。 */
    case WEBSOCKET_EVENT_DATA:
        ws_handle_data(data);
        break;
    /* 链路错误时结束活动期并上报诊断信息。 */
    case WEBSOCKET_EVENT_ERROR:
        ws_handle_error(data);
        break;
    /* 断开、关闭或结束均表示链路终止。 */
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
    case WEBSOCKET_EVENT_FINISH:
        ws_handle_down(event_id, data);
        break;
    /* 其他事件无需业务处理。 */
    default:
        break;
    }
}

/**
 * @brief 启动 AI 对话 WebSocket 连接。
 * @return ESP_OK 表示已连接或已启动连接；失败时返回初始化、状态或底层错误码。
 */
esp_err_t ai_ws_client_connect(void)
{
    /* 客户端初始化失败时不能发起连接。 */
    if (ws_client_lazy_init() != ESP_OK)
    {
        return ESP_FAIL;
    }

    /* WebSocket 已连接时只同步活动标记。 */
    if (esp_websocket_client_is_connected(s_client))
    {
        joyinside_log_warn(TAG, "WebSocket already connected");
        s_active = true;
        return ESP_OK;
    }

    /* 第 1 步：构造本次连接使用的签名 URI。 */
    char *uri = ws_build_signed_uri();

    /* 签名 URI 生成失败时连接参数无效。 */
    if (!uri)
    {
        return ESP_ERR_INVALID_STATE;
    }

    /* 第 2 步：设置 URI 并启动客户端。 */
    /* 记录本次连接尝试时刻，连接成功后用于统计建链耗时。 */
    s_connect_us = esp_timer_get_time();
    ws_diag_reset();
    esp_err_t err = ws_client_start(uri);

    /* 启动失败时返回底层错误码。 */
    if (err != ESP_OK)
    {
        return err;
    }

    s_active = true;
    joyinside_log_info(TAG, "WebSocket connecting to %s (rssi=%d)", AI_WS_BASE_URI, ws_read_rssi());
    return ESP_OK;
}

/**
 * @brief 关闭 AI 对话 WebSocket 连接。
 * @return 客户端存在时返回关闭结果，否则返回 ESP_ERR_INVALID_STATE。
 */
esp_err_t ai_ws_client_disconnect(void)
{
    /* 客户端尚未创建时无法关闭。 */
    if (!s_client)
    {
        joyinside_log_warn(TAG, "WebSocket disconnect: no client");
        return ESP_ERR_INVALID_STATE;
    }

    s_active = false;
    return esp_websocket_client_close(s_client, pdMS_TO_TICKS(5));
}

/**
 * @brief 查询 WebSocket 是否已连接。
 * @return 客户端存在且已连接时为 true，否则为 false。
 */
bool ai_ws_client_is_connected(void)
{
    return s_client && esp_websocket_client_is_connected(s_client);
}

/**
 * @brief 查询 WebSocket 连接流程是否活动。
 * @return 连接请求已启动且尚未终止时为 true，否则为 false。
 */
bool ai_ws_client_is_active(void)
{
    return s_active;
}

/* 循环写入二进制帧，返回实际写入的字节数。 */
static int ws_send_bin_loop(const uint8_t *data, int len)
{
    /* 已发送的字节数。 */
    int sent = 0;

    /* 尚有数据未发送时继续写入。 */
    while (sent < len)
    {
        /* 本轮实际发送的字节数或错误值。 */
        int r = esp_websocket_client_send_bin(s_client, (const char *)data + sent, len - sent,
                                              pdMS_TO_TICKS(AI_WS_SEND_TIMEOUT_MS));

        /* 发送无进展或失败时停止重试。 */
        if (r <= 0)
        {
            break;
        }

        sent += r;
    }
    return sent;
}

/**
 * @brief 完整发送一条二进制 WebSocket 消息。
 * @param[in] data 待发送数据缓冲区。
 * @param[in] len 待发送字节数。
 * @return ESP_OK 表示完整发送，参数、连接状态或发送异常时返回对应错误码。
 */
esp_err_t ai_ws_client_send_bin(const uint8_t *data, int len)
{
    /* 数据为空或长度不为正时参数无效。 */
    if (!data || len <= 0)
    {
        return ESP_ERR_INVALID_ARG;
    }

    /* WebSocket 未连接时不能发送。 */
    if (!ai_ws_client_is_connected())
    {
        return ESP_ERR_INVALID_STATE;
    }

    /* 实际发送长度不足时报告失败。 */
    int sent = ws_send_bin_loop(data, len);
    if (sent != len)
    {
        joyinside_log_warn(TAG, "WS send_bin short write %d/%d, drop", sent, len);
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* 循环写入文本消息，返回实际写入的字节数。 */
static int ws_send_text_loop(const char *text, int len)
{
    /* 已发送的字节数。 */
    int sent = 0;

    /* 尚有文本未发送时继续写入。 */
    while (sent < len)
    {
        /* 本轮实际发送的字节数或错误值。 */
        int r = esp_websocket_client_send_text(s_client, text + sent, len - sent,
                                               pdMS_TO_TICKS(AI_WS_SEND_TIMEOUT_MS));

        /* 返回 0 表示发送超时，小于 0 表示套接字错误。 */
        if (r <= 0)
        {
            joyinside_log_warn(TAG, "WS send_text ret=%d at %d/%d (conn=%d)", r, sent, len,
                               ai_ws_client_is_connected());
            break;
        }

        sent += r;
    }
    return sent;
}

/**
 * @brief 完整发送一条文本 WebSocket 消息。
 * @param[in] text 待发送文本缓冲区。
 * @param[in] len 待发送字节数。
 * @return ESP_OK 表示完整发送，参数、连接状态或发送异常时返回对应错误码。
 */
esp_err_t ai_ws_client_send_text(const char *text, int len)
{
    /* 文本为空或长度不为正时参数无效。 */
    if (!text || len <= 0)
    {
        return ESP_ERR_INVALID_ARG;
    }

    /* WebSocket 未连接时不能发送。 */
    if (!ai_ws_client_is_connected())
    {
        return ESP_ERR_INVALID_STATE;
    }

    /* 非有声书保活消息才输出内容日志。 */
    if (!strstr(text, "AUDIO_BOOK_PING"))
    {
        joyinside_json_dump(TAG, text);
    }

    /* 实际发送长度不足时报告失败。 */
    int sent = ws_send_text_loop(text, len);
    if (sent != len)
    {
        return ESP_FAIL;
    }
    return ESP_OK;
}
