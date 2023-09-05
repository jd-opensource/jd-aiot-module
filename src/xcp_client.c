#include <stdlib.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>

#include "hal_log.h"
#include "xcp_client.h"
#include "xcp_transport.h"

#define WS_CLIENT_RECONNECT_TIMER               5000
#define WS_CLIENT_CONNECT_TIMEOUT               5000
#define WS_CLIENT_LOOP_TIMEOUT                  400
#define WS_CLIENT_SEND_TIMEOUT                  4000

#define WS_CLIENT_DEFAULT_BUFF_SZ               4095

#define WS_CLIENT_PING_INTERVAL                 (60 * 1000)
#define WS_CLIENT_PING_MAX_LOST_CNT             3

typedef struct {
    char *did;
    char *dev_type;
    char *host;
    char *path;
    int port;
    int running;
    int connected;
    int socket_err;
    uint64_t last_connect_timestamp;
    uint64_t last_ping_timestamp;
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

void *xcp_client_new(const char *did, const char *dev_type, const char *DeviceLTPK, const char *DeviceLTSK, const char *ServerLTPK)
{
    xcp_client_ctx_t *ctx = calloc(1, sizeof(xcp_client_ctx_t));
    pthread_mutex_init(&ctx->mux, NULL);
    ctx->did = strdup(did);
    ctx->dev_type = strdup(dev_type);
    dev_info_t dev_info = {
        .did = did,
        .dev_type = dev_type,
        .DeviceLTPK = DeviceLTPK,
        .DeviceLTSK = DeviceLTSK,
        .ServerLTPK = ServerLTPK,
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
    free(ctx->host);
    free(ctx->path);
    free(ctx->did);
    free(ctx->dev_type);
    free(ctx);
}

void xcp_client_set_host(void *p, const char *host, int port, const char *path)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    ctx->port = port;
    free(ctx->host);
    ctx->host = strdup(host);
    free(ctx->path);
    ctx->path = strdup(path);
    hal_log_debug("ws client set host: [%s:%d %s]", ctx->host, ctx->port, ctx->path);
}

static int url_parse(const char *url, char *scheme, int max_scheme_len, char *host, int max_host_len, int *port, char *path, int max_path_len)
{
    const char *scheme_end_ptr = strstr(url, "://");
    const char *host_ptr;
    if (scheme_end_ptr == NULL) {
        scheme[0] = 0;
        host_ptr = url;
    } else {
        int scheme_len = scheme_end_ptr - url;
        if (scheme_len >= max_scheme_len) {
            hal_log_err("scheme_len is too small, need(%d), real(%d)", scheme_len + 1, max_scheme_len);
            return -1;
        }
        memcpy(scheme, url, scheme_len);
        scheme[scheme_len] = 0;
        host_ptr = scheme_end_ptr + 3;
    }

    const char *path_ptr = strchr(host_ptr, '/');
    int host_len;
    if (path_ptr == NULL) {
        host_len = strlen(host_ptr);
        path[0] = '/';
        path[1] = 0;
    } else {
        host_len = path_ptr - host_ptr;
        char *fragment_ptr = strchr(path_ptr, '#');
        int path_len;
        if (fragment_ptr == NULL) {
            path_len = strlen(path_ptr);
        } else {
            path_len = fragment_ptr - path_ptr;
        }
        if (path_len >= max_path_len) {
            hal_log_err("path_len is too small, need(%d), real(%d)", path_len + 1, max_path_len);
            return -1;
        }
        memcpy(path, path_ptr, path_len);
        path[path_len] = 0;
    }

    if (host_len >= max_host_len) {
        hal_log_err("host_len is too small, need(%d), real(%d)", host_len + 1, max_host_len);
        return -1;
    }
    memcpy(host, host_ptr, host_len);
    host[host_len] = 0;
    char *port_ptr = strchr(host, ':');

    if (port_ptr) {
        *port_ptr = 0;
        *port = atoi(port_ptr + 1);
    } else {
        *port = 0;
    }

    return 0;
}

void xcp_client_set_url(void *p, const char *url, int opt_port)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;

    char host[128], path[256], scheme[8];
    int port;
    if(0 != url_parse(url, scheme, sizeof(scheme), host, sizeof(host), &port, path, sizeof(path))) {
        hal_log_err("url parse fail! (%s)", url);
        return;
    }

    if (port == 0)
        port = opt_port;

    free(ctx->host);
    ctx->host = strdup(host);
    free(ctx->path);
    ctx->path = strdup(path);

    if (port != 0)
        ctx->port = port;

    hal_log_debug("ws client set host: [%s:%d %s]", ctx->host, ctx->port, ctx->path);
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
    ctx->last_connect_timestamp = hal_timestamp_get();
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
        .online = 1,
    };
    cJSON *summary = xiot_summary_change_message_create(id, &dev_summary);
    xcp_client_send(ctx, summary);
    cJSON_Delete(summary);
}

static inline void _ping_cnt_clear(xcp_client_ctx_t *ctx)
{
    ctx->last_ping_timestamp = hal_timestamp_get();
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
    cJSON *byebye_result = xiot_ping_iq_create(id, 0);
    xcp_client_send(ctx, byebye_result);
    cJSON_Delete(byebye_result);
}

static void _ping_handle(xcp_client_ctx_t *ctx)
{
    uint64_t timestamp = hal_timestamp_get();
    if (timestamp - ctx->last_ping_timestamp < WS_CLIENT_PING_INTERVAL)
        return;

    if (ctx->ping_cnt >= WS_CLIENT_PING_MAX_LOST_CNT) {
        ctx->socket_err = 1;
        hal_log_err("ping timeout(%d), disconnect", ctx->ping_cnt);
        return;
    }
    if (ctx->ping_cnt) {
        hal_log_warn("ping timeout(%d)", ctx->ping_cnt);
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
    ctx->last_connect_timestamp = hal_timestamp_get() - WS_CLIENT_RECONNECT_TIMER;

    int ret;
    while (ctx->running) {
        if (ctx->socket_err && ctx->connected) {
            _client_disconnect(ctx);
        }

        if (ctx->connected) {
            ret = xcp_read(ctx->xcp, ctx->recv_buf, WS_CLIENT_DEFAULT_BUFF_SZ, WS_CLIENT_LOOP_TIMEOUT);
            if (ret < 0) {
                hal_log_err("ws client read error");
                ctx->socket_err = 1;
            } else if (ret > 0) {
                ctx->recv_buf[ret] = 0;
                hal_log_verbose("recv(%d):\n%s", ret, ctx->recv_buf);
                xiot_cloud_msg_t *cloud_msg = xiot_cloud_msg_parse((char *)ctx->recv_buf, ret);
                if (cloud_msg) {
                    ret = _cloud_msg_pre_process(ctx, cloud_msg);
                    if (ret != 0 && ctx->msg_cb)
                        ctx->msg_cb(ctx->param, cloud_msg);
                    xiot_cloud_msg_free(cloud_msg);
                } else {
                    hal_log_err("cloud msg parse fail");
                }
            } else {
                _ping_handle(ctx);
            }
        } else {
            if (hal_timestamp_get() - ctx->last_connect_timestamp < WS_CLIENT_RECONNECT_TIMER) {
                usleep(WS_CLIENT_LOOP_TIMEOUT * 1000);
            } else {
                ret = xcp_connect(ctx->xcp, ctx->host, ctx->port, ctx->path, WS_CLIENT_CONNECT_TIMEOUT);
                if (ret == 0) {
                    ctx->socket_err = 0;
                    ctx->connected = 1;
                    _ping_cnt_clear(ctx);
                    _dev_update_report(ctx);
                    if (ctx->connect_cb)
                        ctx->connect_cb(ctx->param, 1);
                } else {
                    ctx->last_connect_timestamp = hal_timestamp_get();
                    hal_log_err("ws client connect error, reconnect next %d ms", WS_CLIENT_RECONNECT_TIMER);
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
        hal_log_info("client has already running!");
        return 0;
    }

    if (ctx->host == NULL || !strlen(ctx->host)) {
        hal_log_err("ws client host is not set");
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

    if (pthread_equal(pthread_self(), ctx->pid)) {
        pthread_detach(ctx->pid);
    } else {
        pthread_join(ctx->pid, NULL);
    }
}

int xcp_client_send_raw(void *p, const uint8_t *data, int len)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    if (!ctx->running || !ctx->connected || ctx->socket_err)
        return -1;

    int ret = -1;
    pthread_mutex_lock(&ctx->mux);
    if (ctx->running && ctx->connected && !ctx->socket_err) {
        ret = xcp_write(ctx->xcp, data, len, WS_CLIENT_SEND_TIMEOUT);
        hal_log_verbose("(%d.%d) %s", len, ret, data);
        if (ret != 0) {
            ctx->socket_err = 1;
            hal_log_err("ws client send err");
        }
    }
    pthread_mutex_unlock(&ctx->mux);

    return ret;
}

int xcp_client_send(void *p, cJSON *data)
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    if (!ctx->running || !ctx->connected || ctx->socket_err)
        return -1;

    int ret = -1;
    pthread_mutex_lock(&ctx->mux);
    if (ctx->running && ctx->connected && !ctx->socket_err) {
        char *json_data = cJSON_PrintUnformatted(data);
        if (json_data) {
            int len = strlen(json_data);
            ret = xcp_write(ctx->xcp, (uint8_t *)json_data, len, WS_CLIENT_SEND_TIMEOUT);
            hal_log_verbose("(%d.%d) %s", len, ret, json_data);
            if (ret != 0) {
                ctx->socket_err = 1;
                hal_log_err("ws client send err");
            }
            cJSON_free(json_data);
        } else {
            hal_log_err("cJSON to string fail, mem oob");
            ret = -1;
        }
    }
    pthread_mutex_unlock(&ctx->mux);

    return ret;
}

int xcp_client_get_packet_id(void *p, char id[21])
{
    xcp_client_ctx_t *ctx = (xcp_client_ctx_t *)p;
    if (!ctx->running || !ctx->connected || ctx->socket_err)
        return -1;

    int ret = -1;
    pthread_mutex_lock(&ctx->mux);
    if (ctx->running && ctx->connected && !ctx->socket_err) {
        ret = 0;
        int len = snprintf(id, 20, "%u#%d", (unsigned int)time(NULL), ++ ctx->packet_cnt);
        id[len] = 0;
    }
    pthread_mutex_unlock(&ctx->mux);
    return ret;
}
