#include "iot_color.h"

#include <stdlib.h>
#include <string.h>

#include "joyinside_log.h"

#include "app_mem.h"
#include "http_util.h"
#include "joyinside_hmac.h"
#include "joyinside_time.h"

#define COLOR_GATEWAY_APPID      "jdsmart-device-iot"
#define COLOR_GATEWAY_SECRET_KEY "400bd242e7c543b2a99ef4619fa3e3c5"

#define COLOR_SIGN_BUF_SIZE 1024
#define COLOR_URL_BUF_SIZE  1024

/* 日志标签，用于标识彩云网关模块输出。 */
static const char *TAG = "iot_color";

/* HTTP 响应转发上下文。 */
typedef struct
{
    iot_color_resp_func_t resp; /* 调用方响应处理函数。 */
    void *user;                 /* 原样传回响应处理函数的用户数据。 */
} color_ctx_t;

/**
 * @brief 从 URL 查询串中提取指定参数值。
 * @param[in] url 待解析的 URL。
 * @param[in] param_name 待查找的参数名。
 * @param[out] result 参数值输出缓冲区。
 * @param[in] result_size 输出缓冲区容量。
 * @return 提取成功返回 0；参数不存在或结果过长返回 -1。
 */
static int get_param_value(const char *url, const char *param_name, char *result, size_t result_size)
{
    /* 参数匹配串，内容为“参数名=”。 */
    char search_str[32];
    snprintf(search_str, sizeof(search_str), "%s=", param_name);

    /* 参数值起始位置；未找到参数时为空。 */
    const char *start = strstr(url, search_str);
    /* URL 中不存在目标参数时返回失败。 */
    if (start == NULL)
    {
        return -1;
    }
    start += strlen(search_str);
    /* 参数值结束分隔符；为空表示参数位于查询串末尾。 */
    const char *end = strchr(start, '&');
    /* 参数值长度，用于边界检查与复制。 */
    size_t len = (end != NULL) ? (size_t)(end - start) : strlen(start);
    /* 参数值无法连同终止符写入输出缓冲区时返回失败。 */
    if (len >= result_size)
    {
        return -1;
    }
    memcpy(result, start, len);
    result[len] = '\0';
    return 0;
}

/**
 * @brief 将 HTTP 响应分片转交调用方回调。
 * @param[in] param 响应转发上下文。
 * @param[in] buf 当前响应数据缓冲区。
 * @param[in] len 当前响应数据长度。
 * @param[in] offset 当前分片在完整响应中的偏移。
 * @param[in] content_length 完整响应长度。
 * @return 已注册回调时返回其结果，否则返回 0。
 */
static int color_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    /* 将 HTTP 响应数据转交调用方回调。 */
    (void)offset;
    (void)content_length;
    /* 响应转发上下文，用于访问回调和用户数据。 */
    color_ctx_t *ctx = (color_ctx_t *)param;
    /* 调用方提供响应回调时转交当前数据。 */
    if (ctx->resp)
    {
        return ctx->resp(buf, len, ctx->user);
    }
    return 0;
}

/**
 * @brief 向京东 color gateway 发起带签名的 POST 请求。
 * @param[in] url 含 functionId 和 appid 查询参数的端点 URL。
 * @param[in] body JSON 请求正文。
 * @param[in] resp 响应数据回调。
 * @param[in] user 原样传给响应回调的用户数据。
 * @return 成功返回 ESP_OK；参数、内存、签名或传输失败返回对应错误。
 */
esp_err_t iot_color_request(const char *url, const char *body, iot_color_resp_func_t resp, void *user)
{
    /* URL、正文或响应回调缺失时拒绝请求。 */
    if (!url || !body || !resp)
    {
        return ESP_ERR_INVALID_ARG;
    }

    /* 请求执行状态，统一由函数末尾返回。 */
    esp_err_t status = ESP_OK;
    /* 签名原文缓冲区。 */
    char *buff = NULL;
    /* 十六进制签名字符串。 */
    char *sign = NULL;
    /* 追加时间戳和签名后的完整 URL。 */
    char *full_url = NULL;
    /* URL 中的接口标识。 */
    char functionid[64] =
    {
        0
    };
    /* URL 中的应用标识。 */
    char appid[64] =
    {
        0
    };

    /* 毫秒时间戳字符串，用于签名与请求参数。 */
    char timestamp_str[32] =
    {
        0
    };
    joyinside_timestamp_ms_str(timestamp_str);

    /* URL 缺少 functionId 时无法生成签名。 */
    if (get_param_value(url, "functionId", functionid, sizeof(functionid)) != 0)
    {
        joyinside_log_err(TAG, "Missing functionId in url");
        return ESP_ERR_INVALID_ARG;
    }
    /* URL 缺少 appid 时无法校验目标应用。 */
    if (get_param_value(url, "appid", appid, sizeof(appid)) != 0)
    {
        joyinside_log_err(TAG, "Missing appid in url");
        return ESP_ERR_INVALID_ARG;
    }
    /* appid 与目标网关应用不一致时拒绝发送。 */
    if (strncasecmp(appid, COLOR_GATEWAY_APPID, sizeof(appid)) != 0)
    {
        joyinside_log_err(TAG, "Unexpected color gateway appid: %s", appid);
        return ESP_ERR_INVALID_ARG;
    }

    buff = (char *)app_mem_alloc_psram(COLOR_SIGN_BUF_SIZE);
    full_url = (char *)app_mem_alloc_psram(COLOR_URL_BUF_SIZE);
    /* 签名原文缓冲区或完整 URL 缓冲区任一分配失败时终止请求。 */
    if (!buff || !full_url)
    {
        joyinside_log_err(TAG, "OOM at color request buffers");
        status = ESP_ERR_NO_MEM;
        goto out;
    }

    /* 使用 HMAC-SHA256 签名应用、接口和时间戳。 */
    snprintf(buff, COLOR_SIGN_BUF_SIZE, "%s&%s&%s", appid, functionid, timestamp_str);
    /* HMAC-SHA256 摘要字节。 */
    uint8_t digest[32] =
    {
        0
    };
    /* HMAC 计算失败时终止请求并返回签名错误。 */
    if (hmac_sha256_sign((const unsigned char *)COLOR_GATEWAY_SECRET_KEY,
                         strlen(COLOR_GATEWAY_SECRET_KEY),
                         (const unsigned char *)buff,
                         strlen(buff),
                         digest) != ESP_OK)
    {
        joyinside_log_err(TAG, "hmac_sha256_sign failed");
        status = ESP_FAIL;
        goto out;
    }
    sign = bytes_to_hex(digest, sizeof(digest));
    /* 签名字符串分配失败时返回内存不足。 */
    if (!sign)
    {
        status = ESP_ERR_NO_MEM;
        goto out;
    }

    snprintf(full_url, COLOR_URL_BUF_SIZE, "%s&t=%s&sign=%s", url, timestamp_str, sign);

    /* 响应转发上下文，关联回调及用户数据。 */
    color_ctx_t ctx =
    {
        .resp = resp,
        .user = user
    };
    /* 固定 JSON 请求头。 */
    const char *headers = "Content-Type: application/json;charset=UTF-8\r\n";
    /* HTTP POST 失败时记录传输错误。 */
    if (http_util_post(full_url, headers, body, (int)strlen(body), color_recv_cb, &ctx) != 0)
    {
        joyinside_log_err(TAG, "color gateway POST failed");
        status = ESP_FAIL;
    }

out:
    /* 签名字符串已分配时释放对应堆内存。 */
    if (sign)
    {
        free(sign);
    }
    /* 签名原文缓冲区已分配时释放 PSRAM。 */
    if (buff)
    {
        app_mem_free(buff);
    }
    /* 完整 URL 缓冲区已分配时释放 PSRAM。 */
    if (full_url)
    {
        app_mem_free(full_url);
    }
    return status;
}
