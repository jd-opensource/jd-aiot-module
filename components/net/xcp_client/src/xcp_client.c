#include <stdlib.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>

#include "joyinside_log.h"
#include "joyinside_time.h"
static const char *TAG = "xcp_client";
#include "url_parse.h"
#include "xcp_client.h"
#include "xcp_transport.h"
#include "joyinside_json_dump.h"
#include "mbedtls/sha512.h"

/* 断线后第一次只等 1 s 就重连，连续失败再翻倍退避到 10 s：
 * 固定 10 s 会让一次对端关闭（close_notify）白白多等十秒。 */
#define WS_CLIENT_RECONNECT_MIN_MS              1000
#define WS_CLIENT_RECONNECT_MAX_MS              10000
#define WS_CLIENT_CONNECT_TIMEOUT               5000
#define WS_CLIENT_LOOP_TIMEOUT                  400
#define WS_CLIENT_SEND_TIMEOUT                  4000

#define WS_CLIENT_DEFAULT_BUFF_SZ               4095

#define WS_CLIENT_PING_INTERVAL                 (20 * 1000)
#define WS_CLIENT_PING_MAX_LOST_CNT             3

typedef struct {
    char *did;
    char *dev_type;
    char *url;
    int port;
    int running;
    int connected;
    int socket_err;
    uint32_t last_connect_timestamp;
    uint32_t reconnect_backoff_ms;   /* 下一次重连前要等的毫秒数，连上后复位 */
    uint32_t last_ping_timestamp;
    int ping_cnt;
    uint32_t packet_cnt;
    void *xcp;
    pthread_t pid;
    pthread_mutex_t mux;
    xcp_connect_evt_cb_t connect_cb;
    xcp_msg_cb_t msg_cb;
    void *param;
    uint8_t recv_buf[WS_CLIENT_DEFAULT_BUFF_SZ + 1];
} xcp_client_ctx_t;

void xcp_client_generate_accesskey(char *original, char *accesskey)
{
    if (original == NULL) {
        joyinside_log_err(TAG, "original == NULL");
        return ;
    }

    mbedtls_sha512_context ctx;
    uint8_t originalKey[64];        //原始密钥
    uint8_t hash[64];               //哈希后的密钥
    char hexString[129] = {0};            //哈希值的十六进制字符串 

    size_t originalLength = strlen(original);
    if (originalLength > (sizeof(originalKey) * 2)) {
        joyinside_log_err(TAG, "original is too long");
        return ;
    }

    if (originalLength % 2 != 0) {
        joyinside_log_err(TAG, "Array length is not even, unable to merge into unsigned char array.\n");
        return ;
    }
    for (size_t i = 0; i < originalLength; i+=2) {
        originalKey[i/2] = ((uint8_t)original[i] << 4) | ((uint8_t)original[i+1]);
    }

    mbedtls_sha512_init(&ctx);

    mbedtls_sha512_starts(&ctx, 0);
    mbedtls_sha512_update(&ctx, originalKey, originalLength);
    mbedtls_sha512_finish(&ctx, hash);

    mbedtls_sha512_free(&ctx);

    for(int i = 0; i < sizeof(hash); i++) {
        snprintf(hexString + (i * 2), sizeof(hexString) - (i * 2), "%02x", hash[i]);
    }
    joyinside_log_debug(TAG, "accessKey: %s", hexString);

    /* hexString 恰为 128 hex 字符(SHA512 输出 64 字节 × 2)。strncpy 按源大小
       截断不保证 NUL 终止, 调用方若把 accesskey 当 C 字符串用会越界读。
       显式 NUL 终止: 契约要求 accesskey 容量 >= 129 字节(128 hex + NUL)。 */
    memcpy(accesskey, hexString, 128);
    accesskey[128] = '\0';
}

void *xcp_client_new(const char *did, const char *dev_type, const char *dev_crt, const char *dev_key)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)calloc(1, sizeof(xcp_client_ctx_t));
	if(!ctx)
	{
		joyinside_log_err(TAG, "malloc ctx fail\r\n");
		return NULL;
	}
    pthread_mutex_init(&ctx->mux, NULL);
    ctx->did = strdup(did);
    ctx->dev_type = strdup(dev_type);
    dev_info_t dev_info = {
        .did = did,
        .dev_type = dev_type,
        .dev_cert = dev_crt,
        .dev_prvi_key = dev_key,
#if(XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
        .DeviceLTPK = DEVICELTPK,
        .DeviceLTSK = DEVICELTSK,
        .ServerLTPK = SERVERLTPK,
#endif
    };
    ctx->xcp = xcp_new(&dev_info);
    return ctx;
}

void xcp_client_delete(void *p)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    xcp_client_stop(ctx);
    pthread_mutex_destroy(&ctx->mux);
    xcp_free(ctx->xcp);
    free(ctx->did);
    free(ctx->dev_type);
    free(ctx);
}

void xcp_client_set_url(void *p, const char *url, int opt_port)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;

    ctx->port = opt_port;

    free(ctx->url);
    ctx->url = strdup(url);

    joyinside_log_debug(TAG, "ws client set url: [%s](%d)", ctx->url, ctx->port);
}

void xcp_client_register_notify(void *p, xcp_msg_cb_t msg_cb, xcp_connect_evt_cb_t connect_cb, void *param)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    ctx->msg_cb = msg_cb;
    ctx->connect_cb = connect_cb;
    ctx->param = param;
}

int xcp_client_is_connected(void *p)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    return ctx->connected;
}

static inline void _client_disconnect(xcp_client_ctx_t *ctx)
{
    ctx->connected = 0;
    pthread_mutex_lock(&ctx->mux);
    xcp_disconnect(ctx->xcp);
    pthread_mutex_unlock(&ctx->mux);
    ctx->last_connect_timestamp = joyinside_get_tick_ms();
    if (ctx->connect_cb)
        ctx->connect_cb(ctx->param, 0);
}

static inline void _dev_update_report(xcp_client_ctx_t *ctx)
{
    char id[21];
    xcp_client_get_packet_id(ctx, id);
    xiot_dev_summary_t dev_summary = {
        .did = ctx->did,
        .dev_type = ctx->dev_type,
        .parentId = "",
        .protocol = "",
        .online = 1,
    };
    cJSON *summary = xiot_summary_change_message_create(id, &dev_summary);
    xcp_client_send(ctx, summary);
    cJSON_Delete(summary);
}

static inline void _ping_cnt_clear(xcp_client_ctx_t *ctx)
{
    ctx->last_ping_timestamp = joyinside_get_tick_ms();
    ctx->ping_cnt = 0;
}

static inline void _ping_result(xcp_client_ctx_t *ctx, const char *id)
{
    cJSON *ping_result = xiot_ping_iq_create(id, 0);
    xcp_client_send(ctx, ping_result);
    cJSON_Delete(ping_result);
}

static inline void _byebye_result(xcp_client_ctx_t *ctx, const char *id)
{
    cJSON *byebye_result = xiot_byebye_iq_create(id, 0);
    xcp_client_send(ctx, byebye_result);
    cJSON_Delete(byebye_result);
}

static void _ping_handle(xcp_client_ctx_t *ctx)
{
    uint32_t timestamp = joyinside_get_tick_ms();
    if (timestamp - ctx->last_ping_timestamp < WS_CLIENT_PING_INTERVAL)
        return;

    if (ctx->ping_cnt >= WS_CLIENT_PING_MAX_LOST_CNT) {
        ctx->socket_err = 1;
        joyinside_log_err(TAG, "ping timeout(%d), disconnect", ctx->ping_cnt);
        return;
    }
    if (ctx->ping_cnt) {
        joyinside_log_warn(TAG, "ping timeout(%d)", ctx->ping_cnt);
    }

    ctx->last_ping_timestamp = timestamp;
    ctx->ping_cnt ++;

    char id[21];
    xcp_client_get_packet_id(ctx, id);
    cJSON *ping = xiot_ping_iq_create(id, 1);
    xcp_client_send(ctx, ping);
    cJSON_Delete(ping);
}

static int _cloud_msg_pre_process(xcp_client_ctx_t *ctx, xiot_cloud_msg_t *msg)
{
    switch (msg->type) {
    case XIOT_MSG_TYPE_ERROR:
    case XIOT_MSG_TYPE_IQ_RESULT_BYEBYE:
        break;
    case XIOT_MSG_TYPE_IQ_QUERT_PING:
        _ping_result(ctx, msg->id);
        break;
    case XIOT_MSG_TYPE_IO_QUERY_BYEBYE:
        _byebye_result(ctx, msg->id);
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_PING:
        _ping_cnt_clear(ctx);
        break;
    default:
        return -1;
    }
    return 0;
}

static void *xcp_client_thread(void *p)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    ctx->reconnect_backoff_ms = WS_CLIENT_RECONNECT_MIN_MS;
    ctx->last_connect_timestamp = joyinside_get_tick_ms() - WS_CLIENT_RECONNECT_MIN_MS;

    int ret;
    while (ctx->running) {
        if (ctx->socket_err && ctx->connected) {
            _client_disconnect(ctx);
        }

        if (ctx->connected) {
            memset(ctx->recv_buf, 0, WS_CLIENT_DEFAULT_BUFF_SZ);
            ret = xcp_read(ctx->xcp, ctx->recv_buf, WS_CLIENT_DEFAULT_BUFF_SZ, WS_CLIENT_LOOP_TIMEOUT);
            if (ret < 0) {
                joyinside_log_err(TAG, "ws client read error");
                ctx->socket_err = 1;
            } else if (ret > 0) {
                ctx->recv_buf[ret] = 0;
                if (strstr((char *)ctx->recv_buf, "urn:xiot:ping") == NULL) {
                    joyinside_json_dump(TAG, (char *)ctx->recv_buf);
                }
                xiot_cloud_msg_t *cloud_msg = xiot_cloud_msg_parse((char *)ctx->recv_buf, ret);
                if (cloud_msg) {
                    ret = _cloud_msg_pre_process(ctx, cloud_msg);
                    if (ret != 0 && ctx->msg_cb)
                        ctx->msg_cb(ctx, cloud_msg, ctx->param);
                    xiot_cloud_msg_free(cloud_msg);
                } else {
                    joyinside_log_warn(TAG, "cloud msg parse fail");
                }
            } else {
                _ping_handle(ctx);
            }
        } else {
            uint32_t timestamp = joyinside_get_tick_ms();
            if (timestamp - ctx->last_connect_timestamp < ctx->reconnect_backoff_ms) {
                usleep(WS_CLIENT_LOOP_TIMEOUT * 1000);
            } else {
                ret = xcp_connect(ctx->xcp, ctx->url, ctx->port, WS_CLIENT_CONNECT_TIMEOUT);
                if (ret == 0) {
                    ctx->socket_err = 0;
                    ctx->connected = 1;
                    ctx->reconnect_backoff_ms = WS_CLIENT_RECONNECT_MIN_MS;
                    _ping_cnt_clear(ctx);
                    //_dev_update_report(ctx);
                    if (ctx->connect_cb)
                        ctx->connect_cb(ctx->param, 1);
                } else {
                    uint32_t next_backoff = ctx->reconnect_backoff_ms * 2;
                    ctx->last_connect_timestamp = joyinside_get_tick_ms();
                    ctx->reconnect_backoff_ms = (next_backoff > WS_CLIENT_RECONNECT_MAX_MS)
                                                ? WS_CLIENT_RECONNECT_MAX_MS
                                                : next_backoff;
                    joyinside_log_err(TAG, "ws client connect error, reconnect next %u ms",
                                      (unsigned)ctx->reconnect_backoff_ms);
                }
            }
        }
    }

    if (ctx->connected)
        _client_disconnect(ctx);

    return NULL;
}

int xcp_client_start(void *p)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;

    if (ctx->running) {
        joyinside_log_info(TAG, "client has already running!");
        return 0;
    }

    if (ctx->url == NULL || !strlen(ctx->url)) {
        joyinside_log_err(TAG, "ws client url is not set");
        return -1;
    }

    ctx->running = 1;
    pthread_create(&ctx->pid, NULL, xcp_client_thread, ctx);
    return 0;
}

void xcp_client_stop(void *p)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;

    if (ctx->running == 0)
        return;

    ctx->running = 0;
    pthread_join(ctx->pid, NULL);
}

int xcp_client_send_raw(void *p, const uint8_t *data, int len)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    if (!ctx || !ctx->running || !ctx->connected || ctx->socket_err)
        return -1;

    int ret = -1;
    pthread_mutex_lock(&ctx->mux);
    if (ctx->running && ctx->connected && !ctx->socket_err) {
        ret = xcp_write(ctx->xcp, data, len, WS_CLIENT_SEND_TIMEOUT);
        joyinside_log_info(TAG, "(%d.%d) %s", len, ret, data);
        if (ret != 0) {
            ctx->socket_err = 1;
            joyinside_log_err(TAG, "ws client send err");
        }
    }
    pthread_mutex_unlock(&ctx->mux);

    return ret;
}

int xcp_client_send(void *p, cJSON *data)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    if (!ctx || !ctx->running || !ctx->connected || ctx->socket_err)
        return -1;

    int ret = -1;
    pthread_mutex_lock(&ctx->mux);
    if (ctx->running && ctx->connected && !ctx->socket_err) {
        char *json_data = cJSON_PrintUnformatted(data);
        if (json_data) {
            int len = strlen(json_data);
            ret = xcp_write(ctx->xcp, (uint8_t *)json_data, len, WS_CLIENT_SEND_TIMEOUT);
            /* Ping frames are high-frequency + low-signal: stay silent; failures
               surface via the ping-timeout path and the send-err log below. */
            if (strstr(json_data, "urn:xiot:ping") == NULL) {
                joyinside_json_dump(TAG, json_data);
            }
            if (ret != 0) {
                ctx->socket_err = 1;
                joyinside_log_err(TAG, "ws client send err");
            }
            cJSON_free(json_data);
        } else {
            joyinside_log_err(TAG, "cJSON to string fail, mem oob");
            ret = -1;
        }
    }
    pthread_mutex_unlock(&ctx->mux);

    return ret;
}

int xcp_client_get_packet_id(void *p, char id[21])
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    if (!ctx || !ctx->running || !ctx->connected || ctx->socket_err)
        return -1;

    int ret = -1;
    pthread_mutex_lock(&ctx->mux);
    if (ctx->running && ctx->connected && !ctx->socket_err) {
        ret = 0;
        int len = snprintf(id, 20, "%u#%ld", (unsigned int)time(NULL), ++ ctx->packet_cnt);
        id[len] = 0;
    }
    pthread_mutex_unlock(&ctx->mux);
    return ret;
}
