/* ============================ ai_auth 框架卡 ============================
 * 职责：没有 botid 时走 getToken → device/register 换取 botid 并写入 Flash。
 *
 *   来源（入口 1）       关键链路（本模块）                                    去向（出口 2）
 * ① ensure_botid ─► request_botid ─► get_token_cb ─► request_botid_cb ─► Flash 写入 botid
 *                                    └─► 设备注册 HTTP 请求 ──────────────► joyinside 服务端
 *
 * [前置条件] Flash 里没有 botid；密钥标识、密钥、厂商标识、设备标识齐全
 * 时序：读身份 → 签名 → getToken（最多 3 次，间隔 500 ms）→ 带令牌注册 → 再读 botid 确认
 * 文件职责：ai_auth.c getToken 与设备注册两个 HTTP 请求及其响应解析
 * ======================================================================= */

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

/* HTTP 请求与请求头缓冲区的字节数。 */
#define AI_AUTH_JSON_BUF               1024
/* getToken 请求的最多尝试次数。 */
#define AI_AUTH_RETRY_MAX              3
/* 两次 getToken 之间的等待毫秒数。 */
#define AI_AUTH_RETRY_DELAY_MS         500
/* 32 个十六进制字符加结尾 NUL。 */
#define AI_AUTH_HEX_MD5_LEN            33
/* 应用标识、厂商标识缓冲区的字节数，与 Flash 中保存的长度一致。 */
#define AI_AUTH_SHORT_LEN              32
/* 密钥标识、密钥、设备标识、botid 缓冲区的字节数，与 Flash 中保存的长度一致。 */
#define AI_AUTH_ID_LEN                 64

#define AI_AUTH_GET_TOKEN_URL          "https://joyinside.jd.com/auth/getToken"
#define AI_AUTH_GET_TOKEN_HEADER       "Content-Type: application/json"
#define AI_AUTH_DEVICE_REGISTER        "https://joyinside.jd.com/device/register"

/* 设备注册所需的身份信息，各字段长度与读 Flash 时的上限一致。 */
typedef struct
{
    char ak_id[AI_AUTH_ID_LEN];        /* 访问密钥标识 */
    char ak_secret[AI_AUTH_ID_LEN];    /* 访问密钥 */
    char vendorid[AI_AUTH_SHORT_LEN];  /* 厂商标识 */
    char did[AI_AUTH_ID_LEN];          /* 设备标识 */
} auth_keys_t;

/* 设备注册请求里用到的身份字段与设备标识摘要。 */
typedef struct
{
    char appid[AI_AUTH_SHORT_LEN];     /* 应用标识 */
    char vendorid[AI_AUTH_SHORT_LEN];  /* 厂商标识 */
    char did_md5[AI_AUTH_HEX_MD5_LEN]; /* 设备标识的 MD5 摘要 */
} auth_identity_t;

/* 鉴权模块日志标签。 */
static const char *TAG = "ai_auth";

/* 校验设备注册响应里的业务状态是否为 SUCCESS。 */
static bool is_register_state_ok(cJSON *root)
{
    /* 指向注册响应中的业务状态字段。 */
    cJSON *state = cJSON_GetObjectItem(root, "state");

    /* 状态缺失、类型错误、字符串为空或内容非 SUCCESS 时判定失败。 */
    if (!state || !cJSON_IsString(state) || !state->valuestring ||
        strncmp(state->valuestring, "SUCCESS", strlen(state->valuestring)) != 0)
    {
        joyinside_log_err(TAG, "botid response state not SUCCESS");
        return false;
    }
    return true;
}

/* 读取设备注册响应里的 botid 并写入 Flash，成功返回 0。 */
static int register_save_botid(cJSON *root)
{
    /* 指向注册响应中的 botid 字段。 */
    cJSON *data = cJSON_GetObjectItem(root, "data");

    /* botid 字段缺失、类型错误或字符串为空时判定失败。 */
    if (!data || !cJSON_IsString(data) || !data->valuestring)
    {
        joyinside_log_err(TAG, "botid response missing data");
        return -1;
    }

    /* botid 写入 Flash 失败时返回注册失败。 */
    if (dev_info_set(KV_JOYINSIDE_BOTID, data->valuestring, (int)strlen(data->valuestring)) != ESP_OK)
    {
        joyinside_log_warn(TAG, "Save botid failed");
        return -1;
    }

    joyinside_log_info(TAG, "Save botid success");
    return 0;
}

/* 解析设备注册响应，校验成功后把 botid 写入 Flash。 */
static int request_botid_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    /* http_util_post 提供 NUL 结尾的响应缓冲；提前读到 0 或未知长度超过上限时内容可能不完整，
       当前底层也会忽略回调返回值。 */
    (void)param;
    (void)offset;
    (void)content_length;

    /* 注册响应根对象。 */
    cJSON *root = cJSON_Parse((char *)buf);

    /* JSON 解析失败时无法读取注册结果。 */
    if (!root)
    {
        joyinside_log_err(TAG, "botid response not JSON");
        return 0;
    }

    /* 状态为 SUCCESS 且 botid 已写入 Flash 才算注册成功。 */
    bool ok = is_register_state_ok(root) && register_save_botid(root) == 0;

    cJSON_Delete(root);
    return ok ? len : 0;
}

/* 读取注册所需的 appid、厂商标识和设备标识摘要，成功返回 0。 */
static int token_read_identity(auth_identity_t *identity, const char *did)
{
    memset(identity, 0, sizeof(*identity));

    /* 应用标识读取失败时无法组装注册请求。 */
    if (dev_info_get(KV_JOYINSIDE_APPID, identity->appid, sizeof(identity->appid)) != ESP_OK)
    {
        joyinside_log_err(TAG, "getToken: appid missing");
        return -1;
    }

    /* 厂商标识读取失败时无法组装注册请求。 */
    if (dev_info_get(KV_JOYINSIDE_VENDORID, identity->vendorid, sizeof(identity->vendorid)) != ESP_OK)
    {
        joyinside_log_err(TAG, "getToken: vendorid missing");
        return -1;
    }

    /* 设备标识指针有效且内容非空时才计算摘要。 */
    if (did && did[0])
    {
        ai_crypto_md5_hex(did, (int)strlen(did), identity->did_md5);
    }
    return 0;
}

/* 请求头或请求体已分配时释放对应缓冲区。 */
static void token_free_buffers(char *header, char *request_json)
{
    if (header)
    {
        app_mem_free(header);
    }

    if (request_json)
    {
        app_mem_free(request_json);
    }
}

/* 组装设备注册请求头与设备描述。 */
static void token_format_register_request(char *header,
                                          char *request_json,
                                          const auth_identity_t *identity,
                                          const char *token,
                                          const char *did)
{
    snprintf(header,
             AI_AUTH_JSON_BUF,
             "Authorization: Bearer %s\r\n"
             "Content-Type: application/json; charset=utf-8",
             token);

    snprintf(request_json,
             AI_AUTH_JSON_BUF,
             "{\"appId\":\"%s\",\"productId\":\"%s\",\"deviceId\":\"%s#%s\","
             "\"type\":\"PHYSICAL_ROBOT\",\"vendorId\":\"%s\","
             "\"name\":\"JD_AIoT\",\"resourceAuthedList\":[\"WANG_YI_CLOUD\"]}",
             identity->appid,
             identity->appid,
             did ? did : "",
             identity->did_md5,
             identity->vendorid);
}

/* 携带访问令牌发起设备注册，成功返回 0。 */
static int token_register_device(const char *token, const char *did)
{
    /* 注册请求用到的身份字段与设备标识摘要。 */
    auth_identity_t identity;

    /* 身份读取失败时无法组装注册请求。 */
    if (token_read_identity(&identity, did) != 0)
    {
        return -1;
    }

    /* 准备注册请求头和设备描述。 */
    char *header = (char *)app_mem_alloc_psram(AI_AUTH_JSON_BUF);
    char *request_json = (char *)app_mem_alloc_psram(AI_AUTH_JSON_BUF);

    /* 请求头或请求体任一分配失败时终止注册。 */
    if (!header || !request_json)
    {
        joyinside_log_err(TAG, "getToken: OOM");
        token_free_buffers(header, request_json);
        return -1;
    }

    token_format_register_request(header, request_json, &identity, token, did);

    /* 携带令牌发起设备注册，0 表示注册成功。 */
    int ret = http_util_post(AI_AUTH_DEVICE_REGISTER,
                             header,
                             request_json,
                             (int)strlen(request_json),
                             request_botid_cb,
                             NULL);

    /* 收尾：释放请求缓冲。 */
    token_free_buffers(header, request_json);
    return (ret == 0) ? 0 : -1;
}

/* 解析访问令牌响应，取出令牌并转入设备注册。 */
static int get_token_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    /* http_util_post 提供 NUL 结尾的响应缓冲；提前读到 0 或未知长度超过上限时内容可能不完整，
       当前底层也会忽略回调返回值。 */
    (void)offset;
    (void)content_length;

    /* 保存本次令牌响应关联的设备标识。 */
    const char *did = (const char *)param;

    /* 第 1 步：解析令牌响应根对象。 */
    cJSON *root = cJSON_Parse((char *)buf);

    /* 解析失败表示响应不是有效 JSON。 */
    if (!root)
    {
        joyinside_log_err(TAG, "getToken response not JSON");
        return -1;
    }

    /* 第 2 步：取出访问令牌字段。 */
    cJSON *token = cJSON_GetObjectItem(root, "accessToken");

    /* 字段缺失、类型错误或字符串为空时终止注册。 */
    if (!token || !cJSON_IsString(token) || !token->valuestring)
    {
        joyinside_log_err(TAG, "getToken response missing accessToken");
        cJSON_Delete(root);
        return -1;
    }

    /* 第 3 步：带令牌发起设备注册。 */
    int ret = token_register_device(token->valuestring, did);

    cJSON_Delete(root);
    return (ret == 0) ? len : -1;
}

/* 把签名要素拼成 getToken 请求 JSON。 */
static void token_format_request_json(char *buf,
                                      const char *timestamp_str,
                                      const char *nonce,
                                      const char *access_key_id,
                                      const char *sign,
                                      const char *vendorid)
{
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
}

/* 生成签名要素并组装 getToken 请求 JSON，成功返回 0。 */
static int token_build_request(char *buf, char *access_key_id, char *access_key_secret, char *vendorid)
{
    /* 保存毫秒时间戳字符串。 */
    char timestamp_str[AI_AUTH_SHORT_LEN] =
    {
        0
    };
    /* 保存签名随机数。 */
    char nonce[AI_AUTH_HEX_MD5_LEN] =
    {
        0
    };
    /* 保存 HMAC-MD5 签名。 */
    char sign[AI_AUTH_HEX_MD5_LEN] =
    {
        0
    };

    joyinside_timestamp_ms_str(timestamp_str);
    joyinside_random_string(nonce, sizeof(nonce) - 1);

    /* 任一签名步骤失败时由调用方释放请求缓冲。 */
    if (ai_crypto_signature(access_key_id, access_key_secret, nonce, timestamp_str, NULL, sign) != 0)
    {
        joyinside_log_err(TAG, "request botid: signature failed");
        return -1;
    }

    /* 组装鉴权请求，用于换取访问令牌。 */
    token_format_request_json(buf, timestamp_str, nonce, access_key_id, sign, vendorid);
    return 0;
}

/* 生成 getToken 请求并触发 botid 注册流程，成功返回 0。 */
static int request_botid(char *access_key_id, char *access_key_secret, const char *did, char *vendorid)
{
    /* 保存 getToken 请求 JSON。 */
    char *buf = (char *)app_mem_alloc_psram(AI_AUTH_JSON_BUF);

    /* 请求缓冲分配失败时无法继续鉴权。 */
    if (!buf)
    {
        joyinside_log_err(TAG, "request botid: OOM");
        return -1;
    }

    /* 签名或组装失败时不发请求。 */
    int ret = token_build_request(buf, access_key_id, access_key_secret, vendorid);

    /* 请求已组装时携带它换取访问令牌。 */
    if (ret == 0)
    {
        ret = http_util_post(AI_AUTH_GET_TOKEN_URL,
                             AI_AUTH_GET_TOKEN_HEADER,
                             buf,
                             (int)strlen(buf),
                             get_token_cb,
                             (void *)did);
    }

    app_mem_free(buf);
    return ret;
}

/* 从 Flash 读取注册所需的设备身份，成功返回 ESP_OK。 */
static esp_err_t auth_read_keys(auth_keys_t *keys)
{
    memset(keys, 0, sizeof(*keys));

    /* 任一密钥标识、密钥、厂商标识或设备标识读取失败时拒绝注册。 */
    if (dev_info_get(KV_JOYINSIDE_AK_ID, keys->ak_id, sizeof(keys->ak_id)) != ESP_OK ||
        dev_info_get(KV_JOYINSIDE_AK_SECRET, keys->ak_secret, sizeof(keys->ak_secret)) != ESP_OK ||
        dev_info_get(KV_JOYINSIDE_VENDORID, keys->vendorid, sizeof(keys->vendorid)) != ESP_OK ||
        dev_info_get(KV_DEV_DID, keys->did, sizeof(keys->did)) != ESP_OK)
    {
        joyinside_log_err(TAG, "Ensure botid failed: missing identity keys");
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

/* 最多尝试 AI_AUTH_RETRY_MAX 次 getToken，成功后停止重试。 */
static void auth_request_botid_with_retry(auth_keys_t *keys)
{
    /* 仅外层 getToken 的传输或 HTTP 失败会进入此重试；嵌套注册及响应解析失败不会传回来。 */
    for (int i = 0; i < AI_AUTH_RETRY_MAX; i++)
    {
        /* 本次 getToken 请求成功时停止重试。 */
        if (request_botid(keys->ak_id, keys->ak_secret, keys->did, keys->vendorid) == 0)
        {
            break;
        }

        joyinside_log_warn(TAG, "Request botid attempt %d failed", i + 1);

        /* 尚未达到最大次数时延迟后继续重试。 */
        if (i + 1 < AI_AUTH_RETRY_MAX)
        {
            /* 线性退避，避免连续冲击服务端。 */
            vTaskDelay(pdMS_TO_TICKS(AI_AUTH_RETRY_DELAY_MS));
        }
    }
}

/**
 * @brief 确保设备已取得 botid 并写入 Flash。
 * @return 已存在或配置成功返回 ESP_OK；身份缺失返回 ESP_ERR_INVALID_STATE；配置失败返回 ESP_FAIL。
 */
esp_err_t ai_auth_ensure_botid(void)
{
    /* 保存已配置或新获取的机器人标识。 */
    char botid[AI_AUTH_ID_LEN] =
    {
        0
    };

    /* botid 读取成功且内容非空时直接复用。 */
    if (dev_info_get(KV_JOYINSIDE_BOTID, botid, sizeof(botid)) == ESP_OK && strlen(botid) > 0)
    {
        joyinside_log_info(TAG, "botid already provisioned: %s", botid);
        return ESP_OK;
    }

    /* 第 1 步：校验注册所需的设备身份。 */
    auth_keys_t keys;
    esp_err_t err = auth_read_keys(&keys);

    /* 身份不全时不做注册尝试。 */
    if (err != ESP_OK)
    {
        return err;
    }

    /* 第 2 步：重试换取 botid。 */
    auth_request_botid_with_retry(&keys);

    /* 收尾：最终读取失败或 botid 仍为空时判定配置失败。 */
    if (dev_info_get(KV_JOYINSIDE_BOTID, botid, sizeof(botid)) != ESP_OK || strlen(botid) == 0)
    {
        joyinside_log_err(TAG, "Ensure botid failed: botid not obtained");
        return ESP_FAIL;
    }
    return ESP_OK;
}
