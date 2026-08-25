#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <pthread.h>
#include <unistd.h>

#include "hal_log.h"
#include "mbedtls/sha512.h"

#include "xcp_client.h"
#include "xcp_mem.h"
#include "xcp_transport.h"

#define WS_CLIENT_RECONNECT_TIMER           10000
#define WS_CLIENT_CONNECT_TIMEOUT           5000
#define WS_CLIENT_LOOP_TIMEOUT              400
#define WS_CLIENT_SEND_TIMEOUT              4000

#define WS_CLIENT_DEFAULT_BUFF_SZ           4095

#define WS_CLIENT_PING_INTERVAL             (20 * 1000)
#define WS_CLIENT_PING_MAX_LOST_CNT         3

#define ACCESSKEY_HEX_LEN                   129

typedef struct {
    char                 *did;
    char                 *dev_type;
    char                 *url;
    int                   port;
    int                   running;
    int                   connected;
    int                   socket_err;
    uint32_t              last_connect_timestamp;
    uint32_t              last_ping_timestamp;
    int                   ping_cnt;
    uint32_t              packet_cnt;
    void                 *xcp;
    pthread_t             pid;
    pthread_mutex_t       mux;
    xcp_connect_evt_cb_t  connect_cb;
    xcp_msg_cb_t          msg_cb;
    void                 *param;
    uint8_t               recv_buf[WS_CLIENT_DEFAULT_BUFF_SZ + 1];
} xcp_client_ctx_t;

static int hex_to_nibble(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return -1;
}

static void _client_disconnect(xcp_client_ctx_t *ctx)
{
    ctx->connected = 0;
    pthread_mutex_lock(&ctx->mux);
    xcp_disconnect(ctx->xcp);
    pthread_mutex_unlock(&ctx->mux);
    ctx->last_connect_timestamp = hal_timestamp_get();
    if (ctx->connect_cb) {
        ctx->connect_cb(ctx->param, 0);
    }
}

static void _ping_cnt_clear(xcp_client_ctx_t *ctx)
{
    ctx->last_ping_timestamp = hal_timestamp_get();
    ctx->ping_cnt = 0;
}

static void _ping_result(xcp_client_ctx_t *ctx, const char *id)
{
    cJSON *ping_result = xiot_ping_iq_create(id, 0);
    xcp_client_send(ctx, ping_result);
    cJSON_Delete(ping_result);
}

static void _byebye_result(xcp_client_ctx_t *ctx, const char *id)
{
    cJSON *byebye_result = xiot_byebye_iq_create(id, 0);
    xcp_client_send(ctx, byebye_result);
    cJSON_Delete(byebye_result);
}

static void _ping_handle(xcp_client_ctx_t *ctx)
{
    uint32_t timestamp = hal_timestamp_get();
    if (timestamp - ctx->last_ping_timestamp < WS_CLIENT_PING_INTERVAL) {
        return;
    }

    if (ctx->ping_cnt >= WS_CLIENT_PING_MAX_LOST_CNT) {
        ctx->socket_err = 1;
        hal_log_err("Ping lost %d times, disconnect", ctx->ping_cnt);
        return;
    }
    if (ctx->ping_cnt) {
        hal_log_warn("Ping timeout(%d)", ctx->ping_cnt);
    }

    ctx->last_ping_timestamp = timestamp;
    ctx->ping_cnt++;

    char id[XCP_PACKET_ID_LEN];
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
        case XIOT_MSG_TYPE_IQ_QUERY_PING:
            _ping_result(ctx, msg->id);
            break;
        case XIOT_MSG_TYPE_IQ_QUERY_BYEBYE:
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
    ctx->last_connect_timestamp = hal_timestamp_get() - WS_CLIENT_RECONNECT_TIMER;

    int ret;
    while (ctx->running) {
        if (ctx->socket_err && ctx->connected) {
            _client_disconnect(ctx);
        }

        if (ctx->connected) {
            memset(ctx->recv_buf, 0, WS_CLIENT_DEFAULT_BUFF_SZ);
            ret = xcp_read(ctx->xcp, ctx->recv_buf, WS_CLIENT_DEFAULT_BUFF_SZ, WS_CLIENT_LOOP_TIMEOUT);
            if (ret < 0) {
                hal_log_err("Client read failed");
                ctx->socket_err = 1;
            } else if (ret > 0) {
                ctx->recv_buf[ret] = 0;
                hal_log_debug("recv(%d):%s", ret, ctx->recv_buf);
                xiot_cloud_msg_t *cloud_msg = xiot_cloud_msg_parse((char *)ctx->recv_buf, ret);
                if (cloud_msg) {
                    ret = _cloud_msg_pre_process(ctx, cloud_msg);
                    if (ret != 0 && ctx->msg_cb) {
                        ctx->msg_cb(ctx, cloud_msg, ctx->param);
                    }
                    xiot_cloud_msg_free(cloud_msg);
                } else {
                    hal_log_warn("Cloud message parse failed, len(%d)", ret);
                }
            } else {
                _ping_handle(ctx);
            }
        } else {
            uint32_t timestamp = hal_timestamp_get();
            if (timestamp - ctx->last_connect_timestamp < WS_CLIENT_RECONNECT_TIMER) {
                usleep(WS_CLIENT_LOOP_TIMEOUT * 1000);
            } else {
                ret = xcp_connect(ctx->xcp, ctx->url, ctx->port, WS_CLIENT_CONNECT_TIMEOUT);
                if (ret == 0) {
                    ctx->socket_err = 0;
                    ctx->connected = 1;
                    _ping_cnt_clear(ctx);
                    if (ctx->connect_cb) {
                        ctx->connect_cb(ctx->param, 1);
                    }
                } else {
                    ctx->last_connect_timestamp = hal_timestamp_get();
                    hal_log_err("Connect failed, retry in %d ms", WS_CLIENT_RECONNECT_TIMER);
                }
            }
        }
    }

    if (ctx->connected) {
        _client_disconnect(ctx);
    }

    return NULL;
}

void *xcp_client_new(const char *did, const char *dev_type, const char *dev_crt, const char *dev_key)
{
    if (!did || !dev_type || !dev_crt || !dev_key) {
        hal_log_err("Create client failed: did, dev_type, dev_crt or dev_key is NULL");
        return NULL;
    }

    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)xcp_mem_calloc(1, sizeof(xcp_client_ctx_t));
    if (!ctx) {
        hal_log_err("Create client failed: no memory for ctx");
        return NULL;
    }

    pthread_mutex_init(&ctx->mux, NULL);
    ctx->did = xcp_mem_strdup(did);
    ctx->dev_type = xcp_mem_strdup(dev_type);
    if (!ctx->did || !ctx->dev_type) {
        hal_log_err("Create client failed: no memory for did or dev_type");
        goto new_fail;
    }

    dev_info_t dev_info = {
        .did = did,
        .dev_type = dev_type,
        .dev_cert = dev_crt,
        .dev_prvi_key = dev_key,
#if (XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
        .DeviceLTPK = DEVICELTPK,
        .DeviceLTSK = DEVICELTSK,
        .ServerLTPK = SERVERLTPK,
#endif
    };
    ctx->xcp = xcp_new(&dev_info);
    if (!ctx->xcp) {
        hal_log_err("Create client failed: transport creation failed");
        goto new_fail;
    }

    return ctx;

new_fail:
    xcp_mem_free(ctx->did);
    xcp_mem_free(ctx->dev_type);
    pthread_mutex_destroy(&ctx->mux);
    xcp_mem_free(ctx);
    return NULL;
}

void xcp_client_delete(void *p)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    if (!ctx) {
        return;
    }

    xcp_client_stop(ctx);
    pthread_mutex_destroy(&ctx->mux);
    xcp_free(ctx->xcp);
    xcp_mem_free(ctx->did);
    xcp_mem_free(ctx->dev_type);
    xcp_mem_free(ctx->url);
    xcp_mem_free(ctx);
}

int xcp_client_set_url(void *p, const char *url, int opt_port)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    if (!ctx || !url) {
        hal_log_err("Set url failed: ctx or url is NULL");
        return -1;
    }

    char *new_url = xcp_mem_strdup(url);
    if (!new_url) {
        hal_log_err("Set url failed: no memory for url copy");
        return -1;
    }

    xcp_mem_free(ctx->url);
    ctx->url = new_url;
    ctx->port = opt_port;

    hal_log_debug("Set url: [%s](%d)", ctx->url, ctx->port);
    return 0;
}

void xcp_client_register_notify(void *p, xcp_msg_cb_t msg_cb, xcp_connect_evt_cb_t connect_cb, void *param)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    if (!ctx) {
        return;
    }

    ctx->msg_cb = msg_cb;
    ctx->connect_cb = connect_cb;
    ctx->param = param;
}

int xcp_client_is_connected(void *p)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    if (!ctx) {
        return 0;
    }

    return ctx->connected;
}

int xcp_client_start(void *p)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    if (!ctx) {
        hal_log_err("Start client failed: ctx is NULL");
        return -1;
    }

    if (ctx->running) {
        hal_log_info("Client is already running");
        return 0;
    }

    if (ctx->url == NULL || !strlen(ctx->url)) {
        hal_log_err("Start client failed: url is not set");
        return -1;
    }

    ctx->running = 1;
    int err = pthread_create(&ctx->pid, NULL, xcp_client_thread, ctx);
    if (err != 0) {
        ctx->running = 0;
        hal_log_err("Create client thread failed: %d", err);
        return -1;
    }
    return 0;
}

void xcp_client_stop(void *p)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    if (!ctx || !ctx->running) {
        return;
    }

    ctx->running = 0;

    if (pthread_equal(pthread_self(), ctx->pid)) {
        hal_log_info("Stop called from client thread, join deferred");
        return;
    }

    int err = pthread_join(ctx->pid, NULL);
    if (err != 0) {
        hal_log_err("Join client thread failed: %d", err);
    }
}

int xcp_client_send_raw(void *p, const uint8_t *data, int len)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    if (!ctx) {
        return -1;
    }

    int ret = -1;
    pthread_mutex_lock(&ctx->mux);
    if (ctx->running && ctx->connected && !ctx->socket_err) {
        ret = xcp_write(ctx->xcp, data, len, WS_CLIENT_SEND_TIMEOUT);
        hal_log_debug("(%d.%d) %s", len, ret, data);
        if (ret != 0) {
            ctx->socket_err = 1;
            hal_log_err("Send raw failed, len(%d)", len);
        }
    }
    pthread_mutex_unlock(&ctx->mux);

    return ret;
}

int xcp_client_send(void *p, cJSON *data)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    if (!ctx) {
        return -1;
    }

    int ret = -1;
    pthread_mutex_lock(&ctx->mux);
    if (ctx->running && ctx->connected && !ctx->socket_err) {
        char *json_data = cJSON_PrintUnformatted(data);
        if (json_data) {
            int len = strlen(json_data);
            ret = xcp_write(ctx->xcp, (uint8_t *)json_data, len, WS_CLIENT_SEND_TIMEOUT);
            hal_log_debug("(%d.%d) %s", len, ret, json_data);
            if (ret != 0) {
                ctx->socket_err = 1;
                hal_log_err("Send failed, len(%d)", len);
            }
            cJSON_free(json_data);
        } else {
            hal_log_err("Send failed: cJSON print failed");
            ret = -1;
        }
    }
    pthread_mutex_unlock(&ctx->mux);

    return ret;
}

int xcp_client_get_packet_id(void *p, char id[XCP_PACKET_ID_LEN])
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    if (!ctx || !id) {
        return -1;
    }

    int ret = -1;
    pthread_mutex_lock(&ctx->mux);
    if (ctx->running && ctx->connected && !ctx->socket_err) {
        int len = snprintf(id, XCP_PACKET_ID_LEN, "%u#%u", (unsigned int)time(NULL), ++ctx->packet_cnt);
        if (len < 0 || len >= XCP_PACKET_ID_LEN) {
            ret = -1;
        } else {
            id[len] = 0;
            ret = 0;
        }
    }
    pthread_mutex_unlock(&ctx->mux);

    return ret;
}

int xcp_client_generate_accesskey(const char *original, char *accesskey, size_t accesskey_size)
{
    if (!original || !accesskey) {
        hal_log_err("Generate accesskey failed: original or accesskey is NULL");
        return -1;
    }

    size_t original_len = strlen(original);
    if (original_len == 0 || original_len % 2 != 0) {
        hal_log_err("Generate accesskey failed: original length(%u) is not even", (unsigned int)original_len);
        return -1;
    }

    uint8_t original_key[64];
    if (original_len / 2 > sizeof(original_key)) {
        hal_log_err("Generate accesskey failed: original is too long");
        return -1;
    }

    for (size_t i = 0; i < original_len; i += 2) {
        int high = hex_to_nibble(original[i]);
        int low = hex_to_nibble(original[i + 1]);
        if (high < 0 || low < 0) {
            hal_log_err("Generate accesskey failed: original contains non-hexadecimal characters");
            return -1;
        }
        original_key[i / 2] = (uint8_t)((high << 4) | low);
    }

    if (accesskey_size < ACCESSKEY_HEX_LEN) {
        hal_log_err("Generate accesskey failed: accesskey buffer is too small");
        return -1;
    }

    uint8_t hash[64];
    mbedtls_sha512_context ctx;
    mbedtls_sha512_init(&ctx);
    int err = mbedtls_sha512_starts(&ctx, 0);
    if (err == 0) {
        err = mbedtls_sha512_update(&ctx, original_key, original_len / 2);
    }
    if (err == 0) {
        err = mbedtls_sha512_finish(&ctx, hash);
    }
    mbedtls_sha512_free(&ctx);
    if (err != 0) {
        hal_log_err("Generate accesskey failed: SHA-512 error(%d)", err);
        return -1;
    }

    for (int i = 0; i < (int)sizeof(hash); i++) {
        snprintf(accesskey + (i * 2), 3, "%02x", hash[i]);
    }
    accesskey[sizeof(hash) * 2] = 0;

    hal_log_debug("AccessKey generated: %s", accesskey);
    return 0;
}
