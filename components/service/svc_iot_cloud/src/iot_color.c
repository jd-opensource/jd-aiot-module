#include "iot_color.h"

#include <stdlib.h>
#include <string.h>

#include "joyinside_log.h"

#include "app_mem.h"
#include "http_util.h"
#include "joyinside_hmac.h"
#include "joyinside_time.h"

#define COLOR_GATEWAY_APPID       "jdsmart-device-iot"
#define COLOR_GATEWAY_SECRET_KEY  "400bd242e7c543b2a99ef4619fa3e3c5"

#define COLOR_SIGN_BUF_SIZE       1024
#define COLOR_URL_BUF_SIZE        1024

static const char *TAG = "iot_color";

typedef struct {
    iot_color_resp_func_t resp;
    void                 *user;
} color_ctx_t;

static int get_param_value(const char *url, const char *param_name, char *result, size_t result_size)
{
    char search_str[32];
    snprintf(search_str, sizeof(search_str), "%s=", param_name);

    const char *start = strstr(url, search_str);
    if (start == NULL) {
        return -1;
    }
    start += strlen(search_str);
    const char *end = strchr(start, '&');
    size_t len = (end != NULL) ? (size_t)(end - start) : strlen(start);
    if (len >= result_size) {
        return -1;
    }
    memcpy(result, start, len);
    result[len] = '\0';
    return 0;
}

static int color_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    (void)offset;
    (void)content_length;
    color_ctx_t *ctx = (color_ctx_t *)param;
    if (ctx->resp) {
        return ctx->resp(buf, len, ctx->user);
    }
    return 0;
}

esp_err_t iot_color_request(const char *url, const char *body, iot_color_resp_func_t resp, void *user)
{
    if (!url || !body || !resp) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t status = ESP_OK;
    char *buff = NULL;
    char *sign = NULL;
    char *full_url = NULL;
    char functionid[64] = {0};
    char appid[64] = {0};

    char timestamp_str[32] = {0};
    joyinside_timestamp_ms_str(timestamp_str);

    if (get_param_value(url, "functionId", functionid, sizeof(functionid)) != 0) {
        joyinside_log_err(TAG, "Missing functionId in url");
        return ESP_ERR_INVALID_ARG;
    }
    if (get_param_value(url, "appid", appid, sizeof(appid)) != 0) {
        joyinside_log_err(TAG, "Missing appid in url");
        return ESP_ERR_INVALID_ARG;
    }
    if (strncasecmp(appid, COLOR_GATEWAY_APPID, sizeof(appid)) != 0) {
        joyinside_log_err(TAG, "Unexpected color gateway appid: %s", appid);
        return ESP_ERR_INVALID_ARG;
    }

    buff = (char *)app_mem_alloc_psram(COLOR_SIGN_BUF_SIZE);
    full_url = (char *)app_mem_alloc_psram(COLOR_URL_BUF_SIZE);
    if (!buff || !full_url) {
        joyinside_log_err(TAG, "OOM at color request buffers");
        status = ESP_ERR_NO_MEM;
        goto out;
    }

    /* Signature payload is appid & functionId & timestamp, HMAC-SHA256 with the
       gateway secret, then lowercase-hex — byte-identical to the legacy path. */
    snprintf(buff, COLOR_SIGN_BUF_SIZE, "%s&%s&%s", appid, functionid, timestamp_str);
    uint8_t digest[32] = {0};
    if (hmac_sha256_sign((const unsigned char *)COLOR_GATEWAY_SECRET_KEY, strlen(COLOR_GATEWAY_SECRET_KEY),
                         (const unsigned char *)buff, strlen(buff), digest) != JOYINSIDE_OK) {
        joyinside_log_err(TAG, "hmac_sha256_sign failed");
        status = ESP_FAIL;
        goto out;
    }
    sign = bytes_to_hex(digest, sizeof(digest));
    if (!sign) {
        status = ESP_ERR_NO_MEM;
        goto out;
    }

    snprintf(full_url, COLOR_URL_BUF_SIZE, "%s&t=%s&sign=%s", url, timestamp_str, sign);

    color_ctx_t ctx = { .resp = resp, .user = user };
    const char *headers = "Content-Type: application/json;charset=UTF-8\r\n";
    if (http_util_post(full_url, headers, body, (int)strlen(body), color_recv_cb, &ctx) != 0) {
        joyinside_log_err(TAG, "color gateway POST failed");
        status = ESP_FAIL;
    }

out:
    if (sign) {
        free(sign);
    }
    if (buff) {
        app_mem_free(buff);
    }
    if (full_url) {
        app_mem_free(full_url);
    }
    return status;
}
