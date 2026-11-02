#include "ai_auth.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "joyinside_log.h"
#include "cJSON.h"

#include "app_mem.h"
#include "svc_dev_info.h"
#include "joyinside_time.h"
#include "ai_crypto.h"
#include "http_util.h"

#define AI_AUTH_JSON_BUF 1024
#define AI_AUTH_RETRY_MAX 3
#define AI_AUTH_HEX_MD5_LEN 33 /* 32 个十六进制字符加 NUL */

#define AI_AUTH_GET_TOKEN_URL "https://joyinside.jd.com/auth/getToken"
#define AI_AUTH_GET_TOKEN_HEADER "Content-Type: application/json"
#define AI_AUTH_DEVICE_REGISTER "https://joyinside.jd.com/device/register"

static const char *TAG = "ai_auth"; /* 鉴权模块日志标签。 */

/**
 * @brief 解析设备注册响应并将 botid 写入 Flash。
 * @param[in] param 未使用的回调上下文。
 * @param[in] buf 服务端响应缓冲区。
 * @param[in] len 响应数据长度。
 * @param[in] offset 当前响应分片偏移。
 * @param[in] content_length 完整响应长度。
 * @return 注册成功返回已处理长度，失败返回 0。
 */
static int request_botid_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    /* http_util_post 提供 NUL 结尾的响应缓冲；提前读到 0 或未知长度超过上限时内容可能不完整，
          当前底层也会忽略回调返回值。 */
    /* 解析设备注册响应，校验结果并保存 botid。 */
    (void)param;
    (void)offset;
    (void)content_length;
    int ret = 0; /* 注册响应处理结果。 */
    /* 保存注册响应根对象。 */
    cJSON *root = cJSON_Parse((char *)buf); /* 注册响应根对象。 */
    /* JSON 解析失败时无法读取注册结果。 */
    if (!root)
    {
        joyinside_log_err(TAG, "botid response not JSON");
        return 0;
    }
    /* 校验业务状态并提取注册结果。 */
    /* 指向注册响应中的业务状态字段。 */
    cJSON *state = cJSON_GetObjectItem(root, "state");
    /* 状态缺失、类型错误、字符串为空或内容非 SUCCESS 时判定失败。 */
    if (!state || !cJSON_IsString(state) || !state->valuestring ||
            strncmp(state->valuestring, "SUCCESS", strlen(state->valuestring)) != 0)
    {
        joyinside_log_err(TAG, "botid response state not SUCCESS");
        ret = -1;
        goto out;
    }
    /* 指向注册响应中的 botid 字段。 */
    cJSON *data = cJSON_GetObjectItem(root, "data");
    /* botid 字段缺失、类型错误或字符串为空时判定失败。 */
    if (!data || !cJSON_IsString(data) || !data->valuestring)
    {
        joyinside_log_err(TAG, "botid response missing data");
        ret = -1;
        goto out;
    }
    /* 将 botid 写入 Flash，并释放 JSON 对象。 */
    /* botid 写入 Flash 失败时返回注册失败。 */
    if (dev_info_set(KV_JOYINSIDE_BOTID, data->valuestring, (int)strlen(data->valuestring)) != ESP_OK)
    {
        joyinside_log_warn(TAG, "Save botid failed");
        ret = -1;
        goto out;
    }
    joyinside_log_info(TAG, "Save botid success");

out:
    cJSON_Delete(root);
    return (ret == 0) ? len : 0;
}

/**
 * @brief 解析访问令牌响应并发起设备注册。
 * @param[in] param 指向设备标识字符串。
 * @param[in] buf 服务端响应缓冲区。
 * @param[in] len 响应数据长度。
 * @param[in] offset 当前响应分片偏移。
 * @param[in] content_length 完整响应长度。
 * @return 处理成功返回响应长度，失败返回负值。
 */
static int get_token_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    /* http_util_post 提供 NUL 结尾的响应缓冲；提前读到 0 或未知长度超过上限时内容可能不完整，
          当前底层也会忽略回调返回值。 */
    /* 解析令牌响应并校验设备身份信息。 */
    (void)offset;
    (void)content_length;
    /* 保存本次令牌响应关联的设备标识。 */
    const char *did = (const char *)param;
    /* 记录令牌解析及后续注册结果。 */
    int ret = 0;
    /* 保存设备注册请求头缓冲区。 */
    char *header = NULL;
    /* 保存设备注册 JSON 缓冲区。 */
    char *request_json = NULL;

    /* 解析失败表示响应不是有效 JSON。 */
    cJSON *root = cJSON_Parse((char *)buf);
    if (!root)
    {
        joyinside_log_err(TAG, "getToken response not JSON");
        return -1;
    }
    /* 指向响应中的访问令牌字段。 */
    cJSON *token = cJSON_GetObjectItem(root, "accessToken");
    /* 字段缺失、类型错误或字符串为空时终止注册。 */
    if (!token || !cJSON_IsString(token) || !token->valuestring)
    {
        joyinside_log_err(TAG, "getToken response missing accessToken");
        ret = -1;
        goto out;
    }

    /* 保存应用标识。 */
    char appid[32] =
    {
        0
    };
    /* 保存厂商标识。 */
    char vendorid[32] =
    {
        0
    };
    /* 应用标识读取失败时无法组装注册请求。 */
    if (dev_info_get(KV_JOYINSIDE_APPID, appid, sizeof(appid)) != ESP_OK)
    {
        joyinside_log_err(TAG, "getToken: appid missing");
        ret = -1;
        goto out;
    }
    /* 厂商标识读取失败时无法组装注册请求。 */
    if (dev_info_get(KV_JOYINSIDE_VENDORID, vendorid, sizeof(vendorid)) != ESP_OK)
    {
        joyinside_log_err(TAG, "getToken: vendorid missing");
        ret = -1;
        goto out;
    }

    /* 准备注册请求头和设备描述。 */
    header = (char *)app_mem_alloc_psram(AI_AUTH_JSON_BUF);
    request_json = (char *)app_mem_alloc_psram(AI_AUTH_JSON_BUF);
    /* 请求头或请求体任一分配失败时终止注册。 */
    if (!header || !request_json)
    {
        joyinside_log_err(TAG, "getToken: OOM");
        ret = -1;
        goto out;
    }

    snprintf(header,
                      AI_AUTH_JSON_BUF,
                      "Authorization: Bearer %s\r\n"
                      "Content-Type: application/json; charset=utf-8",
                      token->valuestring);

    /* 保存设备标识的 MD5 十六进制摘要。 */
    char did_md5[AI_AUTH_HEX_MD5_LEN] =
    {
        0
    };
    /* 设备标识指针有效且内容非空时才计算摘要。 */
    if (did && did[0])
    {
        ai_crypto_md5_hex(did, (int)strlen(did), did_md5);
    }
    snprintf(request_json,
                      AI_AUTH_JSON_BUF,
                      "{\"appId\":\"%s\",\"productId\":\"%s\",\"deviceId\":\"%s#%s\","
                      "\"type\":\"PHYSICAL_ROBOT\",\"vendorId\":\"%s\","
                      "\"name\":\"JD_AIoT\",\"resourceAuthedList\":[\"WANG_YI_CLOUD\"]}",
                      appid,
                      appid,
                      did ? did : "",
                      did_md5,
                      vendorid);

    /* 携带令牌发起设备注册。 */
    ret =
            http_util_post(AI_AUTH_DEVICE_REGISTER, header, request_json, (int)strlen(request_json), request_botid_cb, NULL);
    ret = (ret == 0) ? len : -1;

out:
    /* 统一释放响应解析和请求缓冲。 */
    /* 请求头已分配时释放对应缓冲区。 */
    if (header)
    {
        app_mem_free(header);
    }
    /* 请求体已分配时释放对应缓冲区。 */
    if (request_json)
    {
        app_mem_free(request_json);
    }
    cJSON_Delete(root);
    return ret;
}

/**
 * @brief 生成 getToken 请求并触发 botid 注册流程。
 * @param[in] access_key_id 访问密钥标识。
 * @param[in] access_key_secret 访问密钥。
 * @param[in] did 设备标识。
 * @param[in] vendorid 厂商标识。
 * @return HTTP 请求成功返回 0，失败返回负值。
 */
static int request_botid(char *access_key_id, char *access_key_secret, const char *did, char *vendorid)
{
    /* 分配请求缓冲并生成签名要素。 */
    /* 保存 getToken 请求 JSON。 */
    char *buf = (char *)app_mem_alloc_psram(AI_AUTH_JSON_BUF);
    /* 请求缓冲分配失败时无法继续鉴权。 */
    if (!buf)
    {
        joyinside_log_err(TAG, "request botid: OOM");
        return -1;
    }
    /* 保存毫秒时间戳字符串。 */
    char timestamp_str[32] =
    {
        0
    };
    /* 保存签名随机数。 */
    char nonce[33] =
    {
        0
    };
    /* 保存 HMAC-MD5 签名。 */
    char sign[33] =
    {
        0
    };

    joyinside_timestamp_ms_str(timestamp_str);
    joyinside_random_string(nonce, sizeof(nonce) - 1);

    /* 任一签名步骤失败时释放请求缓冲并退出。 */
    if (ai_crypto_signature(access_key_id, access_key_secret, nonce, timestamp_str, NULL, sign) != 0)
    {
        joyinside_log_err(TAG, "request botid: signature failed");
        app_mem_free(buf);
        return -1;
    }

    /* 组装鉴权请求并换取访问令牌。 */
    snprintf(buf,
                      AI_AUTH_JSON_BUF,
                      "{\"accessVersion\":\"V2\",\"accessTimestamp\":\"%s\","
                      "\"accessNonce\":\"%s\",\"accessKeyId\":\"%s\",\"accessSign\":\"%s\","
                      "\"vendorId\":\"%s\"}",
                      timestamp_str,
                      nonce,
                      access_key_id,
                      sign,
                      vendorid);

    /* 保存 getToken 请求结果。 */
    int ret =
            http_util_post(AI_AUTH_GET_TOKEN_URL, AI_AUTH_GET_TOKEN_HEADER, buf, (int)strlen(buf), get_token_cb, (void *)did);
    app_mem_free(buf);
    return ret;
}

/**
 * @brief 确保设备已取得 botid 并写入 Flash。
 * @return 已存在或配置成功返回 ESP_OK；身份缺失返回 ESP_ERR_INVALID_STATE；配置失败返回 ESP_FAIL。
 */
esp_err_t ai_auth_ensure_botid(void)
{
    /* 已配置 botid 时直接复用。 */
    /* 保存已配置或新获取的机器人标识。 */
    char botid[64] =
    {
        0
    };
    /* botid 读取成功且内容非空时直接复用。 */
    if (dev_info_get(KV_JOYINSIDE_BOTID, botid, sizeof(botid)) == ESP_OK && strlen(botid) > 0)
    {
        joyinside_log_info(TAG, "botid already provisioned: %s", botid);
        return ESP_OK;
    }

    /* 校验注册所需的设备身份。 */
    /* 保存访问密钥标识。 */
    char ak_id[64] =
    {
        0
    };
    /* 保存访问密钥。 */
    char ak_secret[64] =
    {
        0
    };
    /* 保存厂商标识。 */
    char vendorid[32] =
    {
        0
    };
    /* 保存设备标识。 */
    char did[64] =
    {
        0
    };
    /* 任一密钥标识、密钥、厂商标识或设备标识读取失败时拒绝注册。 */
    if (dev_info_get(KV_JOYINSIDE_AK_ID, ak_id, sizeof(ak_id)) != ESP_OK ||
            dev_info_get(KV_JOYINSIDE_AK_SECRET, ak_secret, sizeof(ak_secret)) != ESP_OK ||
            dev_info_get(KV_JOYINSIDE_VENDORID, vendorid, sizeof(vendorid)) != ESP_OK ||
            dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK)
    {
        joyinside_log_err(TAG, "Ensure botid failed: missing identity keys");
        return ESP_ERR_INVALID_STATE;
    }

    /* 仅外层 getToken 的传输或 HTTP 失败会进入此重试；嵌套注册及响应解析失败不会透传。 */
    /* i 表示当前 getToken 重试序号。 */
    for (int i = 0; i < AI_AUTH_RETRY_MAX; i++)
    {
        /* 本次 getToken 请求成功时停止重试。 */
        if (request_botid(ak_id, ak_secret, did, vendorid) == 0)
        {
            break;
        }
        joyinside_log_warn(TAG, "Request botid attempt %d failed", i + 1);
        /* 尚未达到最大次数时延迟后继续重试。 */
        if (i + 1 < AI_AUTH_RETRY_MAX)
        {
            /* 线性退避，避免连续冲击服务端。 */
            vTaskDelay(pdMS_TO_TICKS(500));
        }
    }

    /* 最终读取失败或 botid 仍为空时判定配置失败。 */
    if (dev_info_get(KV_JOYINSIDE_BOTID, botid, sizeof(botid)) != ESP_OK || strlen(botid) == 0)
    {
        joyinside_log_err(TAG, "Ensure botid failed: botid not obtained");
        return ESP_FAIL;
    }
    return ESP_OK;
}
