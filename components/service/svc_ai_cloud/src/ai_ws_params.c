#include "ai_ws_params.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "joyinside_log.h"
#include "joyinside_time.h"

#include "app_mem.h"
#include "ai_crypto.h"

/* 鉴权随机字符串的有效字符数。 */
#define WS_NONCE_LEN 16
/* 毫秒时间戳文本缓冲区的字节数。 */
#define WS_TIMESTAMP_LEN 32

/* 标识 WebSocket 鉴权参数模块输出的日志。 */
static const char *TAG = "ai_ws_params";

/**
 * @brief 生成 V2 WebSocket 鉴权查询参数及签名。
 * @param[in] access_key_id 访问密钥标识。
 * @param[in] access_key_secret 访问密钥。
 * @param[in] botid 机器人标识。
 * @param[in] version 鉴权版本。
 * @param[out] access_sign 33 字节签名缓冲区。
 * @return 成功返回动态分配的查询字符串，失败返回 NULL。
 */
char *ai_ws_generate_auth_params(const char *access_key_id,
                                                                  const char *access_key_secret,
                                                                  const char *botid,
                                                                  const char *version,
                                                                  char access_sign[33])
{
    /* 鉴权版本、密钥标识、密钥内容或机器人标识任一为空时，无法生成鉴权参数。 */
    if (!version || !access_key_id || !access_key_secret || !botid)
    {
        joyinside_log_err(TAG, "Auth params: NULL argument");
        return NULL;
    }
    /* 鉴权版本不是 V2 时，拒绝生成不受支持的协议参数。 */
    if (strcasecmp(version, "V2") != 0)
    {
        joyinside_log_err(TAG, "Auth params: unsupported version '%s' (only V2)", version);
        return NULL;
    }

    /* 保存最终返回给调用方的动态鉴权查询字符串。 */
    char *params = NULL;

    /* 保存本次鉴权使用的随机字符串及其结尾空字符。 */
    char nonce[WS_NONCE_LEN + 1] =
    {
        0
    };

    /* 随机字符串生成失败时，无法继续计算鉴权签名。 */
    if (joyinside_random_string(nonce, sizeof(nonce) - 1) != 0)
    {
        joyinside_log_err(TAG, "Auth params: nonce generation failed");
        return NULL;
    }

    /* 保存本次鉴权使用的毫秒时间戳文本。 */
    char timestamp_str[WS_TIMESTAMP_LEN] =
    {
        0
    };
    joyinside_timestamp_ms_str(timestamp_str);

    /* 保存由密钥、随机数、时间戳和机器人标识计算出的签名。 */
    char signature[33] =
    {
        0
    };

    /* 签名计算失败时，无法向调用方提供有效鉴权信息。 */
    if (ai_crypto_signature(
                    (char *)access_key_id, (char *)access_key_secret, nonce, timestamp_str, (char *)botid, signature) != 0)
    {
        joyinside_log_err(TAG, "Auth params: signature failed");
        return NULL;
    }
    strncpy(access_sign, signature, strlen(signature));

    /* 保存本次连接请求的 UUID 文本。 */
    char request_id[UUID_STRING_LEN + 1] =
    {
        0
    };

    /* 请求 UUID 生成失败时，无法构造请求标识和会话标识。 */
    if (uuid_generate(request_id) != 0)
    {
        joyinside_log_err(TAG, "Auth params: requestId generation failed");
        return NULL;
    }

    /* 保存由请求 UUID 和毫秒时间戳拼接成的会话标识。 */
    char session_id[UUID_STRING_LEN + WS_TIMESTAMP_LEN + 2] =
    {
        0
    };

    /* 记录会话标识格式化缓冲区长度，包含分隔符和结尾空字符。 */
    int session_id_len = strlen(request_id) + strlen(timestamp_str) + 2;
    snprintf(session_id, session_id_len, "%s-%s", request_id, timestamp_str);
    session_id[session_id_len - 1] = '\0';

    /* 记录包含固定字段、各动态字段和结尾空字符的查询字符串总长度。 */
    size_t params_len = strlen("?interruptCleanAsrBuf=true&feature=AUDIO_BOOK_V2&botId=") + strlen(botid) +
                                            strlen("&sessionId=") + strlen(session_id) + strlen("&requestId=") + strlen(request_id) +
                                            strlen("&accessKeyId=") + strlen(access_key_id) + strlen("&accessTimestamp=") +
                                            strlen(timestamp_str) + strlen("&accessNonce=") + strlen(nonce) + strlen("&accessVersion=") +
                                            strlen(version) + strlen("&accessSign=") + strlen(signature) + 1;

    /* 按计算长度分配用于拼接 WebSocket 查询参数的缓冲区。 */
    params = (char *)app_mem_alloc(params_len);

    /* 查询参数缓冲区分配失败时，返回空指针表示构造失败。 */
    if (!params)
    {
        joyinside_log_err(TAG, "Auth params: OOM");
        return NULL;
    }
    memset(params, 0x00, params_len);

    snprintf(params,
                      params_len,
                      "?interruptCleanAsrBuf=true&feature=AUDIO_BOOK_V2&botId=%s&sessionId=%s&requestId=%s&accessKeyId=%s"
                      "&accessTimestamp=%s&accessNonce=%s&accessVersion=%s&accessSign=%s",
                      botid,
                      session_id,
                      request_id,
                      access_key_id,
                      timestamp_str,
                      nonce,
                      version,
                      signature);

    return params;
}
