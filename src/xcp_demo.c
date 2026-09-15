#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/stat.h>

#include "hal_log.h"
#include "mbedtls/md5.h"
#include "mbedtls/pk.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"

#include "xcp_client.h"
#include "xcp_demo.h"
#include "xcp_cert_request.h"

/* ------------------------------ Build switches ----------------------------- */

/*
 * Route the demo's websocket transport through esp_websocket_client (ESP-IDF)
 * instead of the built-in hal_websocket implementation. Enable when porting
 * this demo onto an ESP-IDF project; the POSIX build keeps it at 0.
 */
#ifndef XCP_DEMO_USE_ESP_WEBSOCKET
#define XCP_DEMO_USE_ESP_WEBSOCKET    0
#endif

/*
 * Route the demo's HTTP POST requests (certificate request flow) through
 * esp_http_client (ESP-IDF). Independent of the websocket switch: on ESP-IDF
 * both are typically enabled, but porting one at a time also works.
 */
#ifndef XCP_DEMO_USE_ESP_HTTP
#define XCP_DEMO_USE_ESP_HTTP           0
#endif

#if XCP_DEMO_USE_ESP_WEBSOCKET

#include "xcp_ws.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

/*
 * esp_websocket_client adapter for the xcp_ws abstraction layer.
 */
#define ESP_WS_RX_RING_SIZE         (8192)
#define ESP_WS_FRAME_BUFFER_SIZE    (4096)
#define ESP_WS_TASK_STACK_SIZE      (6144)
#define ESP_WS_CONNECT_MARGIN_MS    (3000)

typedef struct {
    esp_websocket_client_handle_t client;
    SemaphoreHandle_t connect_sem;      /*!< Given once the connect attempt settles */
    SemaphoreHandle_t rx_sem;           /*!< Given per received chunk pending in the ring */
    SemaphoreHandle_t rx_mutex;         /*!< Protects the ring */
    uint8_t           ring[ESP_WS_RX_RING_SIZE];
    size_t            rd;
    size_t            wr;
    size_t            count;
    volatile int      connect_ok;
    volatile int      err;
} esp_ws_ctx_t;

static void _esp_ws_ring_push(esp_ws_ctx_t *ctx, const uint8_t *data, int len)
{
    xSemaphoreTake(ctx->rx_mutex, portMAX_DELAY);

    size_t space = ESP_WS_RX_RING_SIZE - ctx->count;
    if ((size_t)len > space) {
        hal_log_warn("esp ws rx ring full, drop %d bytes", len - (int)space);
        len = (int)space;
    }

    size_t first = ESP_WS_RX_RING_SIZE - ctx->wr;
    if (first > (size_t)len) {
        first = (size_t)len;
    }
    memcpy(ctx->ring + ctx->wr, data, first);
    memcpy(ctx->ring, data + first, (size_t)len - first);
    ctx->wr = (ctx->wr + len) % ESP_WS_RX_RING_SIZE;
    ctx->count += (size_t)len;

    xSemaphoreGive(ctx->rx_mutex);
}

static void _esp_ws_event(void *arg, esp_event_base_t base, int32_t event_id, void *event_data)
{
    esp_ws_ctx_t *ctx = (esp_ws_ctx_t *)arg;
    esp_websocket_event_data_t *data = (esp_websocket_event_data_t *)event_data;

    switch (event_id) {
    case WEBSOCKET_EVENT_CONNECTED:
        ctx->connect_ok = 1;
        xSemaphoreGive(ctx->connect_sem);
        break;
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
        ctx->err = 1;
        if (!ctx->connect_ok) {
            xSemaphoreGive(ctx->connect_sem);
        }
        break;
    case WEBSOCKET_EVENT_ERROR:
        ctx->err = 1;
        if (!ctx->connect_ok) {
            xSemaphoreGive(ctx->connect_sem);
        }
        break;
    case WEBSOCKET_EVENT_DATA:
        /* Text(1) / binary(2) payloads, plus continuation(0) chunks of frames
         * larger than the configured buffer. Ping/pong/close stay internal. */
        if ((data->op_code == 0x0 || data->op_code == 0x1 || data->op_code == 0x2) &&
            data->data_len > 0) {
            _esp_ws_ring_push(ctx, (const uint8_t *)data->data_ptr, data->data_len);
            xSemaphoreGive(ctx->rx_sem);
        }
        break;
    default:
        break;
    }
}

static char *_esp_ws_uri_build(const char *url, int opt_port, const xcp_ws_tls_param_t *tls_param)
{
    size_t cap = strlen(url) + 16;  /* room for "wss://" and ":65535" */
    char *uri = (char *)malloc(cap);
    if (uri == NULL) {
        return NULL;
    }

    if (strstr(url, "://") != NULL) {
        snprintf(uri, cap, "%s", url);
    } else {
        snprintf(uri, cap, "%s%s", tls_param != NULL ? "wss://" : "ws://", url);
    }

    if (opt_port < 0 || opt_port > 65535) {
        hal_log_warn("esp ws uri: invalid port override %d, ignored", opt_port);
    } else if (opt_port > 0) {
        const char *scheme_end = strstr(uri, "://");
        size_t scheme_len = (size_t)(scheme_end - uri) + 3;  /* includes "://" */
        const char *host = scheme_end + 3;
        const char *path = strchr(host, '/');
        const char *port;

        if (host[0] == '[') {
            /* IPv6 literal: the port separator is the ':' after the closing ']' */
            const char *bracket = strchr(host, ']');
            port = (bracket != NULL && bracket[1] == ':') ? bracket + 2 : NULL;
        } else {
            port = strchr(host, ':');
        }
        if (port == NULL || (path != NULL && port > path)) {
            size_t host_len = path != NULL ? (size_t)(path - host) : strlen(host);
            size_t path_len = path != NULL ? strlen(path) : 0;
            /* ':' + 5-digit port + NUL */
            size_t tmp_cap = scheme_len + host_len + path_len + 8;
            char *tmp = (char *)malloc(tmp_cap);
            if (tmp != NULL) {
                snprintf(tmp, tmp_cap, "%.*s%.*s:%d%s", (int)scheme_len, uri,
                         (int)host_len, host, opt_port, path != NULL ? path : "");
                free(uri);
                uri = tmp;
            }
        }
    }
    return uri;
}

static void _esp_ws_ctx_free(esp_ws_ctx_t *ctx)
{
    if (ctx->client != NULL) {
        esp_websocket_client_destroy(ctx->client);
    }
    if (ctx->connect_sem != NULL) {
        vSemaphoreDelete(ctx->connect_sem);
    }
    if (ctx->rx_sem != NULL) {
        vSemaphoreDelete(ctx->rx_sem);
    }
    if (ctx->rx_mutex != NULL) {
        vSemaphoreDelete(ctx->rx_mutex);
    }
    free(ctx);
}

static void *_esp_ws_connect(const char *url, int opt_port, const xcp_ws_tls_param_t *tls_param,
                             uint32_t timeout_ms)
{
    if (tls_param != NULL && tls_param->psk != NULL && tls_param->dev_crt == NULL) {
        hal_log_err("esp websocket adapter does not support PSK mode");
        return NULL;
    }

    char *uri = _esp_ws_uri_build(url, opt_port, tls_param);
    if (uri == NULL) {
        hal_log_err("esp ws connect failed: no memory for uri");
        return NULL;
    }

    esp_ws_ctx_t *ctx = (esp_ws_ctx_t *)calloc(1, sizeof(esp_ws_ctx_t));
    if (ctx == NULL) {
        hal_log_err("esp ws connect failed: no memory for ctx");
        free(uri);
        return NULL;
    }
    ctx->connect_sem = xSemaphoreCreateBinary();
    ctx->rx_sem = xSemaphoreCreateCounting(ESP_WS_RX_RING_SIZE, 0);
    ctx->rx_mutex = xSemaphoreCreateMutex();
    if (ctx->connect_sem == NULL || ctx->rx_sem == NULL || ctx->rx_mutex == NULL) {
        hal_log_err("esp ws connect failed: create semaphores failed");
        goto fail;
    }

    esp_websocket_client_config_t cfg = {
        .uri = uri,
        .buffer_size = ESP_WS_FRAME_BUFFER_SIZE,
        .network_timeout_ms = timeout_ms,
        .task_stack = ESP_WS_TASK_STACK_SIZE,
        .disable_auto_reconnect = true,
    };
    if (tls_param != NULL) {
        cfg.cert_pem = tls_param->ca_crt;
        cfg.cert_len = tls_param->ca_crt_len;
        cfg.client_cert = tls_param->dev_crt;
        cfg.client_cert_len = tls_param->dev_crt_len;
        cfg.client_key = tls_param->private_key;
        cfg.client_key_len = tls_param->private_key_len;
    }

    ctx->client = esp_websocket_client_init(&cfg);
    if (ctx->client == NULL) {
        hal_log_err("esp ws connect failed: client init failed");
        goto fail;
    }
    esp_websocket_register_events(ctx->client, WEBSOCKET_EVENT_ANY, _esp_ws_event, ctx);

    if (esp_websocket_client_start(ctx->client) != ESP_OK) {
        hal_log_err("esp ws connect failed: client start failed");
        goto fail;
    }

    TickType_t wait = pdMS_TO_TICKS(timeout_ms + ESP_WS_CONNECT_MARGIN_MS);
    if (xSemaphoreTake(ctx->connect_sem, wait) != pdTRUE || !ctx->connect_ok) {
        hal_log_err("esp ws connect failed: handshake timeout or rejected");
        goto fail;
    }

    hal_log_debug("esp ws connected: %s", uri);
    free(uri);
    return ctx;

fail:
    free(uri);
    _esp_ws_ctx_free(ctx);
    return NULL;
}

static void _esp_ws_disconnect(void *p)
{
    esp_ws_ctx_t *ctx = (esp_ws_ctx_t *)p;
    if (ctx == NULL) {
        return;
    }
    _esp_ws_ctx_free(ctx);
}

static int _esp_ws_write_bin(void *p, const uint8_t *buf, int len, uint32_t timeout_ms)
{
    esp_ws_ctx_t *ctx = (esp_ws_ctx_t *)p;
    if (ctx == NULL || buf == NULL || len < 0) {
        return -1;
    }
    if (len == 0) {
        return 0;
    }

    int ret = esp_websocket_client_send_bin(ctx->client, (const char *)buf, len,
                                            pdMS_TO_TICKS(timeout_ms));
    return ret == len ? 0 : -1;
}

static int _esp_ws_write_text(void *p, const uint8_t *buf, int len, uint32_t timeout_ms)
{
    esp_ws_ctx_t *ctx = (esp_ws_ctx_t *)p;
    if (ctx == NULL || buf == NULL || len < 0) {
        return -1;
    }
    if (len == 0) {
        return 0;
    }

    int ret = esp_websocket_client_send_text(ctx->client, (const char *)buf, len,
                                             pdMS_TO_TICKS(timeout_ms));
    return ret == len ? 0 : -1;
}

static int _esp_ws_read(void *p, uint8_t *buf, int len, uint32_t timeout_ms)
{
    esp_ws_ctx_t *ctx = (esp_ws_ctx_t *)p;
    if (ctx == NULL || buf == NULL || len <= 0) {
        return -1;
    }

    if (ctx->err && ctx->count == 0) {
        return -1;
    }

    TickType_t ticks = pdMS_TO_TICKS(timeout_ms);
    if (ticks == 0) {
        ticks = 1;
    }
    if (xSemaphoreTake(ctx->rx_sem, ticks) != pdTRUE) {
        return ctx->err ? -1 : 0;
    }

    xSemaphoreTake(ctx->rx_mutex, portMAX_DELAY);
    size_t copy = ctx->count < (size_t)len ? ctx->count : (size_t)len;
    if (copy > 0) {
        size_t first = ESP_WS_RX_RING_SIZE - ctx->rd;
        if (first > copy) {
            first = copy;
        }
        memcpy(buf, ctx->ring + ctx->rd, first);
        memcpy(buf + first, ctx->ring, copy - first);
        ctx->rd = (ctx->rd + copy) % ESP_WS_RX_RING_SIZE;
        ctx->count -= copy;
    }
    if (ctx->count > 0) {
        xSemaphoreGive(ctx->rx_sem);
    }
    xSemaphoreGive(ctx->rx_mutex);

    return (int)copy;
}

static const xcp_ws_hooks_t g_esp_ws_hooks = {
    .connect = _esp_ws_connect,
    .disconnect = _esp_ws_disconnect,
    .write = _esp_ws_write_bin,
    .write_text = _esp_ws_write_text,
    .read = _esp_ws_read,
};

#endif /* XCP_DEMO_USE_ESP_WEBSOCKET */

#if XCP_DEMO_USE_ESP_HTTP

#include "xcp_http.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"

/*
 * esp_http_client adapter for the xcp_http hooks.
 *
 * Server verification uses the IDF certificate bundle: enable
 * CONFIG_MBEDTLS_CERTIFICATE_BUNDLE in sdkconfig, otherwise esp-tls refuses
 * the TLS setup (esp_crt_bundle_attach resolves to nothing and the request
 * fails with ESP_ERR_MBEDTLS_SSL_SETUP_FAILED). The JD cert gateways chain
 * to GlobalSign Root CA - R3, which the default bundle carries.
 */
#define DEMO_HTTP_RX_CHUNK           (1024)
#define DEMO_HTTP_TIMEOUT_MS         (10000)
#define DEMO_HTTP_RESP_MARGIN        (64)

static int _demo_http_post(const char *url, int opt_port, const char *headers,
                           const char *body, int body_len,
                           xcp_http_recv_cb_t recv_cb, void *param)
{
    if (url == NULL) {
        return -1;
    }

    esp_http_client_config_t cfg = {
        .url = url,
        .port = opt_port > 0 ? opt_port : 0,
        .method = HTTP_METHOD_POST,
        .timeout_ms = DEMO_HTTP_TIMEOUT_MS,
        .buffer_size = DEMO_HTTP_RX_CHUNK,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        hal_log_err("esp http init failed");
        return -1;
    }

    int ret = -1;
    char *resp = NULL;

    /* Extra headers: the built-in hal_http takes raw "Key: value\r\n" lines;
     * esp_http_client wants one header per call with the colon stripped. */
    if (headers != NULL) {
        const char *line = headers;
        while (line != NULL && *line != '\0') {
            const char *eol = strstr(line, "\r\n");
            size_t line_len = eol != NULL ? (size_t)(eol - line) : strlen(line);
            const char *colon = memchr(line, ':', line_len);
            if (colon != NULL) {
                char key[64] = {0};
                char value[256] = {0};
                size_t key_len = colon - line;
                size_t val_len = line_len - key_len - 1;
                if (key_len < sizeof(key) && val_len < sizeof(value)) {
                    memcpy(key, line, key_len);
                    memcpy(value, colon + 1, val_len);
                    if (value[0] == ' ') {
                        memmove(value, value + 1, val_len);
                    }
                    esp_http_client_set_header(client, key, value);
                }
            }
            line = eol != NULL ? eol + 2 : NULL;
        }
    }

    if (esp_http_client_open(client, body_len) != ESP_OK) {
        hal_log_err("esp http open failed");
        goto exit;
    }

    if (body != NULL && body_len > 0) {
        int written = esp_http_client_write(client, body, body_len);
        if (written != body_len) {
            hal_log_err("esp http write body failed, written(%d) want(%d)", written, body_len);
            goto exit;
        }
    }

    int content_length = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status < 200 || status >= 300) {
        hal_log_err("esp http response status(%d)", status);
        goto exit;
    }

    /* content_length is -1 for chunked responses; read until EOF then */
    size_t cap = content_length > 0 ? (size_t)content_length + DEMO_HTTP_RESP_MARGIN
                                    : DEMO_HTTP_RX_CHUNK;
    resp = (char *)malloc(cap);
    if (resp == NULL) {
        hal_log_err("esp http response alloc failed");
        goto exit;
    }

    size_t total = 0;
    while (1) {
        if (total == cap) {
            char *grown = (char *)realloc(resp, cap * 2);
            if (grown == NULL) {
                hal_log_err("esp http response grow failed");
                goto exit;
            }
            resp = grown;
            cap *= 2;
        }
        int n = esp_http_client_read(client, resp + total, cap - total);
        if (n < 0) {
            hal_log_err("esp http read failed");
            goto exit;
        }
        if (n == 0) {
            break;
        }
        total += n;
    }

    if (recv_cb != NULL && total > 0) {
        if (recv_cb(param, (unsigned char *)resp, (int)total, 0, (int)total) != 0) {
            hal_log_err("esp http recv_cb failed");
            goto exit;
        }
    }

    ret = 0;

exit:
    if (resp != NULL) {
        free(resp);
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ret;
}

static const xcp_http_hooks_t g_esp_http_hooks = {
    .post = _demo_http_post,
};

#endif /* XCP_DEMO_USE_ESP_HTTP */

/* ------------------------------ Demo callbacks ----------------------------- */

static int g_running = 1;
static const char *g_demo_did = DEV_DID;

static void _demo_sig_handler(int sig)
{
    hal_log_info("Catch signal(%d), exit", sig);
    g_running = 0;
}

static void xcp_connect_cb(void *param, int is_connect)
{
    hal_log_info("[%s:%d] xcp connect(%d)", __func__, __LINE__, is_connect);
}

static void _get_children(void *client, const char *id)
{
    cJSON *get_child = xiot_get_children_result_iq_create(id, NULL, 0);
    xcp_client_send(client, get_child);
    cJSON_Delete(get_child);
}

static void _read_prop(void *client, const char *id, xiot_query_read_prop_params_t *read_prop_params)
{
    xiot_prop_result_t *result = calloc(read_prop_params->prop_cnt, sizeof(xiot_prop_result_t));
    if (!result) {
        hal_log_err("Allocate read prop result failed");
        return;
    }
    for (int i = 0; i < read_prop_params->prop_cnt; i++) {
        result[i].status = -404;
        result[i].description = "no prop report";
    }
    cJSON *read_result = xiot_property_read_result_iq_create(id, read_prop_params->info, result,
                                                            read_prop_params->prop_cnt);
    xcp_client_send(client, read_result);

    free(result);
    cJSON_Delete(read_result);
}

static void _write_prop(void *client, const char *id, xiot_query_write_prop_params_t *write_prop_params)
{
    xiot_prop_result_t *result = calloc(write_prop_params->prop_cnt, sizeof(xiot_prop_result_t));
    if (!result) {
        hal_log_err("Allocate write prop result failed");
        return;
    }
    for (int i = 0; i < write_prop_params->prop_cnt; i++) {
        result[i].status = 0;
        result[i].description = "OK";
    }

    cJSON *write_result = xiot_property_write_result_iq_create(id, write_prop_params->info, result,
                                                              write_prop_params->prop_cnt);
    xcp_client_send(client, write_result);

    free(result);
    cJSON_Delete(write_result);
}

static void _action_out(void *client, const char *id, xiot_query_action_params_t *action_in)
{
    xiot_action_result_t *result = calloc(action_in->action_cnt, sizeof(xiot_action_result_t));
    if (!result) {
        hal_log_err("Allocate action result failed");
        return;
    }
    for (int i = 0; i < action_in->action_cnt; i++) {
        result[i].status = 0;
        result[i].description = NULL;
        result[i].action.arg_cnt = 0;
        result[i].action.args = NULL;
        result[i].action.info = action_in->actions[i].info;
    }
    cJSON *action_out = xiot_action_result_iq_create(id, result, action_in->action_cnt);
    xcp_client_send(client, action_out);

    free(result);
    cJSON_Delete(action_out);
}

static void _access_key_process(const char *access_key)
{
    uint8_t output[16];
    char device_token[33];

    if (mbedtls_md5((const unsigned char *)access_key, strlen(access_key), output) != 0) {
        hal_log_err("MD5 compute failed");
        return;
    }
    for (int i = 0; i < 16; i++) {
        sprintf(&device_token[i * 2], "%02x", output[i]);
    }
    device_token[32] = '\0';
    hal_log_info("device Token: %s", device_token);
}

static void xcp_msg(void *ctx, xiot_cloud_msg_t *msg, void *param)
{
    (void)param;

    hal_log_info("[%s:%d] xcp msg(%d)", __func__, __LINE__, msg->type);
    switch (msg->type) {
        case XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP:
            _write_prop(ctx, msg->id, &msg->write_prop);
            break;
        case XIOT_MSG_TYPE_IQ_QUERY_READ_PROP:
            _read_prop(ctx, msg->id, &msg->read_prop);
            break;
        case XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS:
            _action_out(ctx, msg->id, &msg->action_invoke);
            break;
        case XIOT_MSG_TYPE_IQ_QUERY_READ_CHILDS:
            _get_children(ctx, msg->id);
            break;
        case XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY:
            if (msg->get_key.access_key != NULL) {
                hal_log_info("accessKey: %s", msg->get_key.access_key);
                _access_key_process(msg->get_key.access_key);
            }
            break;
        case XIOT_MSG_TYPE_IQ_RESULT_SET_ACCESS_KEY:
            break;
        case XIOT_MSG_TYPE_MESSAGE_DEV_BIND:
            if (!strcmp(msg->dev_bind_unbind.did, g_demo_did)) {
                hal_log_info("dev bind: user_id(%s)", msg->dev_bind_unbind.ownerId);
            }
            break;
        case XIOT_MSG_TYPE_MESSAGE_DEV_UNBIND:
            if (!strcmp(msg->dev_bind_unbind.did, g_demo_did)) {
                hal_log_info("device unbind by user(%s)!", msg->dev_bind_unbind.ownerId);
            }
            break;
        case XIOT_MSG_TYPE_IQ_RESULT_START_TRANSMISSION:
            break;
        case XIOT_MSG_TYPE_IQ_RESULT_STOP_TRANSMISSION:
            hal_log_info("Received stop-transmission result");
            break;
        case XIOT_MSG_TYPE_IQ_RESULT_GET_TIMESTAMP:
            if (msg->get_timestamp.receive != NULL && msg->get_timestamp.transmit != NULL) {
                uint64_t receive_time = strtoull(msg->get_timestamp.receive, NULL, 16);
                uint64_t transmit_time = strtoull(msg->get_timestamp.transmit, NULL, 16);
                hal_log_info("cloud timestamp, receive(%llu) transmit(%llu)",
                             (unsigned long long)receive_time, (unsigned long long)transmit_time);
                // offset = timestamp_calc(receive_time, transmit_time);
                // timestamp_ntp = cli_rx_time - offset;
            }
            break;
        case XIOT_MSG_TYPE_IQ_ERROR:
            break;
        default:
            break;
    }
}

/* --------------------------- Certificate-mode login ------------------------- */

#if (XCP_CONNECT_MODE == XCP_TLS_CRT_MODE)

#if !XCP_DEMO_USE_FIXED_CERT
/* Filled from local storage or the certificate request flow; with the fixed
 * certificate the PEMs from xcp_demo.h are used directly instead */
static xcp_cert_info_t g_demo_cert;

/* Local certificate store, laid out like an ssh-keygen keypair:
 * the certificate (public part, did appended as a "# did:" comment after the
 * PEM, like the comment field of an authorized_keys entry) in
 * xcp_demo_cert.pem, mode 0644, and the private key alone in xcp_demo_key.pem,
 * mode 0600. A device provisions its certificate exactly once, so the stored
 * pair is reused and the request only runs when a file is missing. Delete the
 * files (or, on a real device, a full flash erase) to provision a new one. */
#define DEMO_CERT_STORE_CERT             "xcp_demo_cert.pem"
#define DEMO_CERT_STORE_KEY              "xcp_demo_key.pem"
#define DEMO_CERT_DID_COMMENT            "# did: "

static int _demo_store_write(const char *path, const char *data, mode_t mode)
{
    char tmp[64];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);

    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd < 0) {
        hal_log_err("Save cert failed: open %s", tmp);
        return -1;
    }

    size_t len = strlen(data);
    ssize_t written = write(fd, data, len);
    close(fd);
    if (written != (ssize_t)len) {
        hal_log_err("Save cert failed: short write to %s", tmp);
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, path) != 0) {
        hal_log_err("Save cert failed: rename %s", path);
        unlink(tmp);
        return -1;
    }
    /* rename() keeps the temporary file's mode; re-assert it in case the
     * file already existed with different permissions */
    chmod(path, mode);
    return 0;
}

/* Read a whole file into buf as NUL-terminated text (raw, no parsing) */
static int _demo_store_read(const char *path, char *buf, size_t buf_size)
{
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return -1;
    }

    size_t got = fread(buf, 1, buf_size - 1, fp);
    fclose(fp);
    buf[got] = '\0';
    return 0;
}

static int _demo_cert_save(const xcp_cert_info_t *info)
{
    /* private key first: if the cert write then fails, the mismatched pair is
     * rejected on load and a fresh certificate is requested */
    if (_demo_store_write(DEMO_CERT_STORE_KEY, info->private_key, 0600) != 0) {
        return -1;
    }

    char cert_with_did[XCP_CERT_PEM_MAX_LEN + sizeof(DEMO_CERT_DID_COMMENT) + XCP_CERT_DID_MAX_LEN];
    int len = snprintf(cert_with_did, sizeof(cert_with_did), "%s%s%s%s\n",
                       info->cert,
                       info->cert[strlen(info->cert) - 1] == '\n' ? "" : "\n",
                       DEMO_CERT_DID_COMMENT, info->did);
    if (len < 0 || (size_t)len >= sizeof(cert_with_did)) {
        hal_log_err("Save cert failed: certificate with did comment overflows buffer");
        return -1;
    }

    return _demo_store_write(DEMO_CERT_STORE_CERT, cert_with_did, 0644);
}

static int _demo_cert_load(xcp_cert_info_t *info)
{
    memset(info, 0x00, sizeof(*info));

    /* one extra line worth of room for the appended did comment */
    char cert[XCP_CERT_PEM_MAX_LEN + sizeof(DEMO_CERT_DID_COMMENT) + XCP_CERT_DID_MAX_LEN];
    char key[XCP_CERT_PEM_MAX_LEN];
    if (_demo_store_read(DEMO_CERT_STORE_CERT, cert, sizeof(cert)) != 0 ||
        _demo_store_read(DEMO_CERT_STORE_KEY, key, sizeof(key)) != 0) {
        return -1;  /* no stored certificate yet */
    }

    /* split at the "# did:" comment after the PEM footer; the marker cannot
     * appear inside base64 data, so a plain search is unambiguous */
    char *did = strstr(cert, DEMO_CERT_DID_COMMENT);
    if (did == NULL) {
        hal_log_warn("Load dev cert failed: no did comment in %s", DEMO_CERT_STORE_CERT);
        return -1;
    }
    *did = '\0';  /* the PEM ends at the footer newline */
    did += strlen(DEMO_CERT_DID_COMMENT);
    size_t did_len = strcspn(did, "\r\n");
    if (did_len == 0 || did_len >= sizeof(info->did)) {
        hal_log_warn("Load dev cert failed: bad did comment");
        return -1;
    }
    memcpy(info->did, did, did_len);
    info->did[did_len] = '\0';

    /* reject a mismatched pair: a half-updated store must not reach the
     * TLS handshake with a cert that does not match the private key */
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_pk_context pk;
    mbedtls_x509_crt crt;
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_pk_init(&pk);
    mbedtls_x509_crt_init(&crt);
    int ret = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, NULL, 0);
    if (ret == 0) {
        ret = mbedtls_x509_crt_parse(&crt, (const unsigned char *)cert, strlen(cert) + 1);
    }
    if (ret == 0) {
        ret = mbedtls_pk_parse_key(&pk, (const unsigned char *)key, strlen(key) + 1, NULL, 0, NULL, NULL);
    }
    if (ret == 0) {
        ret = mbedtls_pk_check_pair(&crt.pk, &pk, mbedtls_ctr_drbg_random, &drbg);
    }
    mbedtls_entropy_free(&entropy);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_pk_free(&pk);
    mbedtls_x509_crt_free(&crt);
    if (ret != 0) {
        hal_log_warn("Load dev cert failed: cert/key mismatch (-0x%04x), requesting a new one", -ret);
        return -1;
    }

    snprintf(info->cert, sizeof(info->cert), "%s", cert);
    snprintf(info->private_key, sizeof(info->private_key), "%s", key);
    return 0;
}
#endif

/**
 * @brief  Certificate-mode login flow: obtain the device credentials and build
 *         the access point URL
 *
 *         With XCP_DEMO_USE_FIXED_CERT the provisioned certificate embedded in
 *         xcp_demo.h is used directly and the HTTP request stage is skipped;
 *         otherwise the certificate is requested from TEST_CERT_REQUEST_URL
 *         only when no certificate is stored locally yet — the fetched
 *         certificate is persisted through the save hook passed to the
 *         request and reused on every later run.
 *
 * @param[out] url_buf  Access point URL buffer
 * @param[in]  url_len  Size of url_buf
 * @param[out] dev_crt   Device certificate in PEM format, borrowed pointer
 * @param[out] dev_key   Device private key in PEM format, borrowed pointer
 *
 * @return
 *       - 0  On success
 *       - -1 On failure
 */
static int _demo_cert_login(char *url_buf, int url_len, const char **dev_crt, const char **dev_key)
{
#if XCP_DEMO_USE_FIXED_CERT
    *dev_crt = DEMO_FIXED_DEV_CERT_PEM;
    *dev_key = DEMO_FIXED_DEV_KEY_PEM;
    g_demo_did = DEV_DID;

    hal_log_info("Use fixed device certificate, did: %s", g_demo_did);
    snprintf(url_buf, url_len, CERT_SERVER_URL_FMT, g_demo_did,
            DEV_PRODUCT_ID, DEV_FEATURE_VERSION);

    return 0;
#else
    /* A certificate is requested once per device: register the local file
     * store's load, reuse the stored copy when present, and only request
     * otherwise (the request persists through _demo_cert_save). */
    if (xcp_cert_store_register(_demo_cert_load) != 0) {
        hal_log_err("Register cert store error.");
        return -1;
    }

    if (_demo_cert_load(&g_demo_cert) == 0) {
        hal_log_info("Use stored device certificate, did: %s", g_demo_cert.did);
    } else if (xcp_cert_request_dev_cert(DEV_CERT_TOKEN, TEST_CERT_REQUEST_URL,
                                         _demo_cert_save, &g_demo_cert) != XCP_CERT_OK) {
        hal_log_err("Request dev cert error.");
        return -1;
    }

    xcp_cert_request_info_dump(&g_demo_cert);

    *dev_crt = g_demo_cert.cert;
    *dev_key = g_demo_cert.private_key;
    g_demo_did = g_demo_cert.did;

    snprintf(url_buf, url_len, TEST_CERT_SERVER_URL_FMT, g_demo_cert.did,
            DEV_PRODUCT_ID, DEV_FEATURE_VERSION);

    return 0;
#endif
}

#endif /* XCP_TLS_CRT_MODE */

/* ---------------------------------- main ----------------------------------- */

int main(void)
{
    char url_buf[DEMO_URL_MAX_LEN] = {0};
    const char *crt = NULL;
    const char *key = NULL;

    signal(SIGINT, _demo_sig_handler);

#if XCP_DEMO_USE_ESP_WEBSOCKET
    if (xcp_ws_hooks_register(&g_esp_ws_hooks) != 0) {
        hal_log_err("Register esp websocket hooks failed");
        return -1;
    }
#endif

#if XCP_DEMO_USE_ESP_HTTP
    if (xcp_http_hooks_register(&g_esp_http_hooks) != 0) {
        hal_log_err("Register esp http hooks failed");
        return -1;
    }
#endif

#if (XCP_CONNECT_MODE == XCP_TLS_CRT_MODE)
    /* Certificate mode: obtain the device credentials, then build the access point URL */
    if (_demo_cert_login(url_buf, sizeof(url_buf), &crt, &key) != 0) {
        hal_log_err("Cert login prepare error.");
        return -1;
    }
#else
    snprintf(url_buf, sizeof(url_buf), "%s", TEST_SERVER_URL);
#endif

    hal_log_info("Connect iot cloud url: %s", url_buf);

    void *client_ctx = xcp_client_new(g_demo_did, DEV_TYPE, crt, key);
    if (!client_ctx) {
        return -1;
    }

    if (xcp_client_set_url(client_ctx, url_buf, 0) != 0) {
        xcp_client_delete(client_ctx);
        return -1;
    }
    xcp_client_register_notify(client_ctx, xcp_msg, xcp_connect_cb, client_ctx);

    if (xcp_client_start(client_ctx) != 0) {
        hal_log_err("Start xcp client failed");
        xcp_client_delete(client_ctx);
        return -1;
    }

    while (g_running) {
        sleep(1);
    }

    xcp_client_stop(client_ctx);
    xcp_client_delete(client_ctx);

    return 0;
}
