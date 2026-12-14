#include <stdlib.h>
#include <string.h>

#include "esp_http_client.h"
#include "joyinside_log.h"
#include "http_util.h"

#define HTTP_UTIL_TIMEOUT_MS   15000
#define HTTP_UTIL_READ_BUF     4096

int http_util_download(const char *url, long range_start, http_util_recv_cb_t cb, void *param)
{
    joyinside_log_info("http dl url: %s", url ? url : "NULL");

    esp_http_client_config_t cfg = {
        .url               = url,
        .timeout_ms        = HTTP_UTIL_TIMEOUT_MS,
        .buffer_size       = HTTP_UTIL_READ_BUF,
        // 按产品要求不校验服务器证书: 不挂 CA/bundle, 由 CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY=y 落到不校验。
        .keep_alive_enable = false,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return -1;

    char *buf = malloc(HTTP_UTIL_READ_BUF);
    int ret = -1;
    if (!buf) goto cleanup;

    if (range_start > 0) {
        char range[40];
        snprintf(range, sizeof(range), "bytes=%ld-", range_start);
        esp_http_client_set_header(client, "Range", range);
    }
    if (esp_http_client_open(client, 0) != ESP_OK) goto cleanup;

    int64_t clen = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status < 200 || status >= 300) { joyinside_log_err("http dl status=%d", status); goto cleanup; }
    // ★续传(range_start>0)必须命中 206, 否则判失败(200 会与已收字节错位)。
    if (range_start > 0 && status != 206) { joyinside_log_err("http dl resume expected 206 got %d", status); goto cleanup; }
    if (clen <= 0) { joyinside_log_err("http dl no Content-Length (clen=%lld)", (long long)clen); goto cleanup; }

    long cur = (range_start > 0) ? range_start : 0;
    while (1) {
        int r = esp_http_client_read(client, buf, HTTP_UTIL_READ_BUF);
        if (r < 0) goto cleanup;                       // 读错误/超时
        if (r == 0) {                                  // 连接结束: 数据齐=下完; 否则=中途断开
            ret = esp_http_client_is_complete_data_received(client) ? 0 : -1;
            goto cleanup;
        }
        if (cb && cb(param, (unsigned char *)buf, r, (int)cur, (int)clen) != 0)
            goto cleanup;                              // 回调要求中止
        cur += r;
    }

cleanup:
    free(buf);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ret;
}

// 把 "K: V\r\nK2: V2\r\n" 形式的多行头串逐条 set 到 client(strtok 会吞掉空行与首尾 \r\n)。
static void http_util_set_headers(esp_http_client_handle_t client, const char *headers)
{
    if (!headers || !headers[0]) return;
    char *h = strdup(headers);
    if (!h) return;
    char *save = NULL;
    for (char *line = strtok_r(h, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = '\0';
        char *val = colon + 1;
        while (*val == ' ') val++;                     // 跳过 ": " 后的空格
        esp_http_client_set_header(client, line, val);
    }
    free(h);
}

int http_util_post(const char *url, const char *headers, const char *body, int body_len,
                   http_util_recv_cb_t cb, void *param)
{
    joyinside_log_info("http post url: %s", url ? url : "NULL");

    esp_http_client_config_t cfg = {
        .url               = url,
        .method            = HTTP_METHOD_POST,
        .timeout_ms        = HTTP_UTIL_TIMEOUT_MS,
        // 按产品要求不校验服务器证书(见 CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY=y)。
        .keep_alive_enable = false,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return -1;

    int ret = -1;
    char *resp = NULL;

    http_util_set_headers(client, headers);
    // esp_http_client_open 的 write_len 即请求体长度, 会自动带上 Content-Length 头。
    if (esp_http_client_open(client, body_len) != ESP_OK) goto cleanup;
    if (body_len > 0 && esp_http_client_write(client, body, body_len) != body_len) goto cleanup;

    int64_t clen = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status < 200 || status >= 300) { joyinside_log_err("http post status=%d", status); goto cleanup; }

    // 读完整响应体到一块缓冲, 再一次性喂 cb。
    int total = (clen > 0) ? (int)clen : HTTP_UTIL_READ_BUF;
    resp = malloc(total + 1);
    if (!resp) goto cleanup;

    int got = 0;
    while (got < total) {
        int r = esp_http_client_read(client, resp + got, total - got);
        if (r < 0) goto cleanup;
        if (r == 0) break;                             // EOF(响应体读尽)
        got += r;
    }
    resp[got] = '\0';
    if (cb && got > 0) cb(param, (unsigned char *)resp, got, 0, got);
    ret = 0;   // HTTP 成功即返回 0(cb 结果不影响返回值)

cleanup:
    free(resp);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ret;
}
