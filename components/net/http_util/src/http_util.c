#include "http_util.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "joyinside_log.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"

#include "app_mem.h"

#define HTTP_UTIL_TIMEOUT_MS   15000
/* 上云引导类 POST（getToken、设备注册、公共配置）只发几百字节 JSON，正常链路几秒内完成。
 * timeout_ms 只约束单次 TCP 建连，DNS 解析时间不在这个预算里：按 15 s 算，
 * 网络短暂不通时单次失败要 20~30 s，白等期间重试也发不出去，所以 POST 单独收短，
 * 失败交给调用方的退避重试去接住。 */
#define HTTP_UTIL_POST_TIMEOUT_MS   8000
#define HTTP_UTIL_READ_BUF     4096

static const char *TAG = "http_util";

typedef struct {
    bool seen;
    long start;
    long end;
    long total;
} http_range_meta_t;

static esp_err_t http_download_event(esp_http_client_event_t *evt)
{
    http_range_meta_t *meta = (http_range_meta_t *)evt->user_data;
    if (meta && evt->event_id == HTTP_EVENT_ON_HEADER && evt->header_key && evt->header_value &&
        strcasecmp(evt->header_key, "Content-Range") == 0) {
        meta->seen = sscanf(evt->header_value, "bytes %ld-%ld/%ld",
                            &meta->start, &meta->end, &meta->total) == 3;
    }
    return ESP_OK;
}

int http_util_download(const char *url, long range_start, http_util_recv_cb_t cb, void *param)
{
    http_range_meta_t range_meta = {0};
    esp_http_client_config_t cfg = {
        .url               = url,
        .timeout_ms        = HTTP_UTIL_TIMEOUT_MS,
        .buffer_size       = HTTP_UTIL_READ_BUF,
        .crt_bundle_attach = esp_crt_bundle_attach,   /* https TLS via IDF built-in bundle */
        .keep_alive_enable = false,
        .event_handler     = http_download_event,
        .user_data         = &range_meta,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        joyinside_log_err(TAG, "Download failed: client init");
        return -1;
    }

    char *buf = (char *)app_mem_alloc_psram(HTTP_UTIL_READ_BUF);
    int ret = -1;
    if (!buf) {
        joyinside_log_err(TAG, "Download failed: OOM");
        goto cleanup;
    }

    if (range_start > 0) {
        char range[40];
        snprintf(range, sizeof(range), "bytes=%ld-", range_start);
        esp_http_client_set_header(client, "Range", range);
    }
    if (esp_http_client_open(client, 0) != ESP_OK) {
        joyinside_log_err(TAG, "Download failed: open");
        goto cleanup;
    }

    int64_t clen = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    /* Range 请求返回 200 表示服务器忽略续传。 */
    if (range_start > 0 && status == 200) {
        joyinside_log_warn(TAG, "Download failed: server ignored Range");
        ret = HTTP_UTIL_ERR_RANGE_UNSUPPORTED;
        goto cleanup;
    }
    if (status < 200 || status >= 300) {
        joyinside_log_err(TAG, "Download failed: status=%d", status);
        goto cleanup;
    }
    /* A resume (range_start>0) must hit 206, else the byte offsets desync. */
    if (range_start > 0 && status != 206) {
        joyinside_log_err(TAG, "Download failed: resume expected 206 got %d", status);
        goto cleanup;
    }
    if (range_start > 0 &&
        (!range_meta.seen || range_meta.start != range_start ||
         range_meta.end < range_meta.start || range_meta.total != range_meta.end + 1 ||
         range_meta.end - range_meta.start + 1 != clen)) {
        joyinside_log_err(TAG, "Download failed: invalid Content-Range");
        goto cleanup;
    }
    if (clen <= 0) {
        joyinside_log_err(TAG, "Download failed: no Content-Length (clen=%lld)", (long long)clen);
        goto cleanup;
    }

    long cur = (range_start > 0) ? range_start : 0;
    while (1) {
        int r = esp_http_client_read(client, buf, HTTP_UTIL_READ_BUF);
        if (r < 0) {
            joyinside_log_err(TAG, "Download failed: read error");
            goto cleanup;
        }
        if (r == 0) {
            ret = esp_http_client_is_complete_data_received(client) ? 0 : -1;
            if (ret != 0) {
                joyinside_log_err(TAG, "Download failed: connection closed mid-stream");
            }
            goto cleanup;
        }
        if (cb && cb(param, (unsigned char *)buf, r, (int)cur, (int)clen) != 0) {
            joyinside_log_warn(TAG, "Download aborted by callback");
            goto cleanup;
        }
        cur += r;
    }

cleanup:
    if (buf) {
        app_mem_free(buf);
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ret;
}

static void http_util_set_headers(esp_http_client_handle_t client, const char *headers)
{
    if (!headers || !headers[0]) {
        return;
    }
    char *h = app_mem_strdup(headers);
    if (!h) {
        joyinside_log_err(TAG, "Set headers failed: OOM");
        return;
    }
    char *save = NULL;
    for (char *line = strtok_r(h, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        char *colon = strchr(line, ':');
        if (!colon) {
            continue;
        }
        *colon = '\0';
        char *val = colon + 1;
        while (*val == ' ') {
            val++;
        }
        esp_http_client_set_header(client, line, val);
    }
    app_mem_free(h);
}

int http_util_post(const char *url, const char *headers, const char *body, int body_len,
                   http_util_recv_cb_t cb, void *param)
{
    esp_http_client_config_t cfg = {
        .url               = url,
        .method            = HTTP_METHOD_POST,
        .timeout_ms        = HTTP_UTIL_POST_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .keep_alive_enable = false,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        joyinside_log_err(TAG, "Post failed: client init");
        return -1;
    }

    int ret = -1;
    char *resp = NULL;

    http_util_set_headers(client, headers);
    if (esp_http_client_open(client, body_len) != ESP_OK) {
        joyinside_log_err(TAG, "Post failed: open");
        goto cleanup;
    }
    if (body_len > 0 && esp_http_client_write(client, body, body_len) != body_len) {
        joyinside_log_err(TAG, "Post failed: body write");
        goto cleanup;
    }

    int64_t clen = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status < 200 || status >= 300) {
        joyinside_log_err(TAG, "Post failed: status=%d", status);
        goto cleanup;
    }

    int total = (clen > 0) ? ((clen > INT_MAX) ? HTTP_UTIL_READ_BUF : (int)clen) : HTTP_UTIL_READ_BUF;
    resp = (char *)app_mem_alloc_psram(total + 1);
    if (!resp) {
        joyinside_log_err(TAG, "Post failed: OOM for %d bytes", total + 1);
        goto cleanup;
    }

    int got = 0;
    while (got < total) {
        int r = esp_http_client_read(client, resp + got, total - got);
        if (r < 0) {
            joyinside_log_err(TAG, "Post failed: read error");
            goto cleanup;
        }
        if (r == 0) {
            break;
        }
        got += r;
    }
    resp[got] = '\0';
    /* 带回调的请求要由回调确认响应可用：空响应或回调返回负数都按失败处理，
       否则服务端返回错误页或空包时，业务侧会把“连上了”当成“拿到了数据”而跳过重试。 */
    if (cb != NULL && (got == 0 || cb(param, (unsigned char *)resp, got, 0, got) < 0))
    {
        joyinside_log_err(TAG, "Post failed: unusable response (got %d)", got);
        goto cleanup;
    }
    ret = 0;

cleanup:
    if (resp) {
        app_mem_free(resp);
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ret;
}
