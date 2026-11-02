#include "iot_color.h"

#include <stdlib.h>
#include <string.h>

#include "joyinside_log.h"

#include "app_mem.h"
#include "http_util.h"
#include "joyinside_hmac.h"
#include "joyinside_time.h"

/* ============================ iot_color 框架卡 ============================
 * 职责：给京东 color gateway 拼签名、发 POST，并把响应分片转交调用方回调。
 *
 *   来源（入口 1）                  关键链路（本文件）                             去向（出口 2）
 * ① iot_provision.c ─► iot_color_request ─[url/body/resp 有效]─► 解析 functionId、appid
 *                                                            ├─► HMAC-SHA256 签名、拼完整 URL
 *                                                            └─► http_util_post ──► color gateway
 *                        color_recv_cb ─► 调用方 resp 回调 ──► 写入调用方缓冲区
 *
 * [前置条件] URL 必须带 functionId 和 appid，且 appid 必须是 jdsmart-device-iot。
 * 时序：取时间戳 → 解析 URL → 分配缓冲区 → 签名 → 拼完整 URL → POST → 释放缓冲区
 * ======================================================================== */

#define COLOR_GATEWAY_APPID                        "jdsmart-device-iot"
#define COLOR_GATEWAY_SECRET_KEY                   "400bd242e7c543b2a99ef4619fa3e3c5"

/* 签名原文和完整 URL 的缓冲区长度，单位字节。 */
#define COLOR_SIGN_BUF_SIZE                        1024
#define COLOR_URL_BUF_SIZE                         1024

/* 从 URL 里解析出来的参数缓冲区长度，单位字节。 */
#define COLOR_PARAM_BUF_SIZE                       64
#define COLOR_SEARCH_BUF_SIZE                      32
#define COLOR_TIMESTAMP_BUF_SIZE                   32

/* HMAC-SHA256 摘要长度，单位字节。 */
#define COLOR_DIGEST_SIZE                          32

/* 日志标签，用于标识彩云网关模块输出。 */
static const char *TAG = "iot_color";

/* 一次 color gateway 请求的处理现场：URL 参数、临时缓冲区和签名。 */
typedef struct
{
    char  functionid[COLOR_PARAM_BUF_SIZE];        /* URL 里的接口标识，参与签名。 */
    char  appid[COLOR_PARAM_BUF_SIZE];             /* URL 里的应用标识，参与签名。 */
    char  timestamp_str[COLOR_TIMESTAMP_BUF_SIZE]; /* 毫秒时间戳，参与签名和 URL。 */
    char *sign_buff;                               /* 签名原文缓冲区，来自 PSRAM。 */
    char *sign;                                    /* 十六进制签名，来自堆。 */
    char *full_url;                                /* 追加参数后的完整 URL，来自 PSRAM。 */
} color_req_t;

/* HTTP 响应转发上下文。 */
typedef struct
{
    iot_color_resp_func_t resp;                    /* 调用方响应处理函数。 */
    void *user;                                    /* 原样传回响应处理函数的用户数据。 */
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
    char search_str[COLOR_SEARCH_BUF_SIZE]; /* 匹配串，内容是"参数名="。 */
    snprintf(search_str, sizeof(search_str), "%s=", param_name);

    /* 参数值起始位置；URL 里没有该参数时返回失败。 */
    const char *start = strstr(url, search_str);
    if (start == NULL)
    {
        return -1;
    }
    start += strlen(search_str);

    /* 参数值到 '&' 或 URL 末尾为止，长度用于边界检查和复制。 */
    const char *end = strchr(start, '&');
    size_t len = (end != NULL) ? (size_t)(end - start) : strlen(start);

    /* 参数值连终止符放不进输出缓冲区时返回失败。 */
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
    (void)offset;
    (void)content_length;
    color_ctx_t *ctx = (color_ctx_t *)param; /* 响应转发上下文，含回调和用户数据。 */

    /* 调用方提供了响应回调时转交当前数据。 */
    if (ctx->resp)
    {
        return ctx->resp(buf, len, ctx->user);
    }
    return 0;
}

/* 释放本次请求分配过的缓冲区，未分配的直接跳过。 */
static void color_req_release(color_req_t *req)
{
    if (req->sign)
    {
        free(req->sign);
        req->sign = NULL;
    }
    if (req->sign_buff)
    {
        app_mem_free(req->sign_buff);
        req->sign_buff = NULL;
    }
    if (req->full_url)
    {
        app_mem_free(req->full_url);
        req->full_url = NULL;
    }
}

/* 分配签名原文和完整 URL 缓冲区，任一失败都按内存不足处理。 */
static esp_err_t color_req_alloc(color_req_t *req)
{
    req->sign_buff = (char *)app_mem_alloc_psram(COLOR_SIGN_BUF_SIZE);
    req->full_url = (char *)app_mem_alloc_psram(COLOR_URL_BUF_SIZE);

    if (!req->sign_buff || !req->full_url)
    {
        joyinside_log_err(TAG, "OOM at color request buffers");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/* 从 URL 取 functionId 和 appid，并确认 appid 就是本网关。 */
static esp_err_t color_parse_url(const char *url, color_req_t *req)
{
    /* URL 缺 functionId 时无法生成签名。 */
    if (get_param_value(url, "functionId", req->functionid, sizeof(req->functionid)) != 0)
    {
        joyinside_log_err(TAG, "Missing functionId in url");
        return ESP_ERR_INVALID_ARG;
    }

    /* URL 缺 appid 时无法校验目标应用。 */
    if (get_param_value(url, "appid", req->appid, sizeof(req->appid)) != 0)
    {
        joyinside_log_err(TAG, "Missing appid in url");
        return ESP_ERR_INVALID_ARG;
    }

    /* appid 与目标网关应用不一致时拒绝发送。 */
    if (strncasecmp(req->appid, COLOR_GATEWAY_APPID, sizeof(req->appid)) != 0)
    {
        joyinside_log_err(TAG, "Unexpected color gateway appid: %s", req->appid);
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

/* 用 HMAC-SHA256 签 appid、functionId 和时间戳，得到十六进制签名。 */
static esp_err_t color_sign_request(color_req_t *req)
{
    uint8_t digest[COLOR_DIGEST_SIZE] = { 0 }; /* HMAC-SHA256 摘要。 */

    /* 第 1 步：拼签名原文 appid&functionId&timestamp。 */
    snprintf(req->sign_buff, COLOR_SIGN_BUF_SIZE, "%s&%s&%s", req->appid, req->functionid,
             req->timestamp_str);

    /* 第 2 步：算 HMAC-SHA256 摘要，算不出来就结束请求。 */
    if (hmac_sha256_sign((const unsigned char *)COLOR_GATEWAY_SECRET_KEY,
                         strlen(COLOR_GATEWAY_SECRET_KEY),
                         (const unsigned char *)req->sign_buff, strlen(req->sign_buff),
                         digest) != ESP_OK)
    {
        joyinside_log_err(TAG, "hmac_sha256_sign failed");
        return ESP_FAIL;
    }

    /* 第 3 步：摘要转十六进制串，转换失败按内存不足处理。 */
    req->sign = bytes_to_hex(digest, sizeof(digest));
    if (!req->sign)
    {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/* 在原始 URL 后追加时间戳和签名。 */
static void color_build_full_url(color_req_t *req, const char *url)
{
    snprintf(req->full_url, COLOR_URL_BUF_SIZE, "%s&t=%s&sign=%s", url, req->timestamp_str,
             req->sign);
}

/* 带固定 JSON 头发 POST，响应分片转交调用方回调。 */
static esp_err_t color_post(const char *full_url, const char *body, iot_color_resp_func_t resp,
                            void *user)
{
    /* 响应转发上下文，关联回调和用户数据。 */
    color_ctx_t ctx =
    {
        .resp = resp,
        .user = user
    };
    const char *headers = "Content-Type: application/json;charset=UTF-8\r\n"; /* 固定 JSON 请求头。 */

    /* 发送失败时记录传输错误。 */
    if (http_util_post(full_url, headers, body, (int)strlen(body), color_recv_cb, &ctx) != 0)
    {
        joyinside_log_err(TAG, "color gateway POST failed");
        return ESP_FAIL;
    }
    return ESP_OK;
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
    color_req_t req = { 0 };   /* 本次请求的 URL 参数和临时缓冲区。 */
    esp_err_t status = ESP_OK; /* 请求结果，统一在函数末尾返回。 */

    /* 前置条件：URL、正文或响应回调缺失时拒绝请求。 */
    if (!url || !body || !resp)
    {
        return ESP_ERR_INVALID_ARG;
    }

    /* 第 1 步：取时间戳，从 URL 解析 functionId 和 appid。 */
    joyinside_timestamp_ms_str(req.timestamp_str);
    status = color_parse_url(url, &req);
    if (status != ESP_OK)
    {
        return status;
    }

    /* 第 2 步：分配缓冲区并签名，任一步失败都释放缓冲区后返回。 */
    status = color_req_alloc(&req);
    if (status == ESP_OK)
    {
        status = color_sign_request(&req);
    }
    if (status != ESP_OK)
    {
        color_req_release(&req);
        return status;
    }

    /* 第 3 步：拼完整 URL 并发送，响应由 color_recv_cb 转交调用方。 */
    color_build_full_url(&req, url);
    status = color_post(req.full_url, body, resp, user);

    /* 收尾：释放签名串、签名原文和完整 URL。 */
    color_req_release(&req);
    return status;
}
