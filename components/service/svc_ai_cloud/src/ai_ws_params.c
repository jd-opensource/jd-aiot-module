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
#define WS_NONCE_LEN                                         16
/* 毫秒时间戳文本缓冲区的字节数。 */
#define WS_TIMESTAMP_LEN                                     32
/* HMAC-MD5 签名缓冲区的字节数，32 个十六进制字符加结尾空字符。 */
#define WS_SIGN_LEN                                          33

/* 一次鉴权参数生成用到的中间结果，各步骤共用同一份缓冲区。 */
typedef struct
{
    char nonce[WS_NONCE_LEN + 1];                            /* 随机字符串 */
    char timestamp[WS_TIMESTAMP_LEN];                        /* 毫秒时间戳文本 */
    char signature[WS_SIGN_LEN];                             /* HMAC-MD5 签名 */
    char request_id[UUID_STRING_LEN + 1];                    /* 请求 UUID */
    char session_id[UUID_STRING_LEN + WS_TIMESTAMP_LEN + 2]; /* 会话标识 */
} auth_params_t;

/* 标识 WebSocket 鉴权参数模块输出的日志。 */
static const char *TAG = "ai_ws_params";

/* 生成随机字符串、毫秒时间戳和 HMAC-MD5 签名，签名同时写回调用方缓冲区。 */
static int auth_params_make_signature(auth_params_t *ctx,
                                     const char *access_key_id,
                                     const char *access_key_secret,
                                     const char *botid,
                                     char access_sign[33])
{
    /* 随机字符串生成失败时，无法继续计算鉴权签名。 */
    if (joyinside_random_string(ctx->nonce, sizeof(ctx->nonce) - 1) != 0)
    {
        joyinside_log_err(TAG, "Auth params: nonce generation failed");
        return -1;
    }

    joyinside_timestamp_ms_str(ctx->timestamp);

    /* 签名计算失败时，无法向调用方提供有效鉴权信息。 */
    if (ai_crypto_signature((char *)access_key_id,
                            (char *)access_key_secret,
                            ctx->nonce,
                            ctx->timestamp,
                            (char *)botid,
                            ctx->signature) != 0)
    {
        joyinside_log_err(TAG, "Auth params: signature failed");
        return -1;
    }
    strncpy(access_sign, ctx->signature, strlen(ctx->signature));
    return 0;
}

/* 生成请求 UUID，并用请求 UUID 与毫秒时间戳拼出会话标识。 */
static int auth_params_make_session_id(auth_params_t *ctx)
{
    /* 请求 UUID 生成失败时，无法构造请求标识和会话标识。 */
    if (uuid_generate(ctx->request_id) != 0)
    {
        joyinside_log_err(TAG, "Auth params: requestId generation failed");
        return -1;
    }

    /* 会话标识长度包含分隔符和结尾空字符。 */
    int session_id_len = strlen(ctx->request_id) + strlen(ctx->timestamp) + 2;
    snprintf(ctx->session_id, session_id_len, "%s-%s", ctx->request_id, ctx->timestamp);
    ctx->session_id[session_id_len - 1] = '\0';
    return 0;
}

/* 按各字段长度算出查询串总字节数，包含固定字段、动态字段和结尾空字符。 */
static size_t auth_params_query_len(const auth_params_t *ctx, const char *access_key_id, const char *botid,
                                    const char *version)
{
    return strlen("?interruptCleanAsrBuf=true&feature=AUDIO_BOOK_V2&botId=") + strlen(botid) +
           strlen("&sessionId=") + strlen(ctx->session_id) +
           strlen("&requestId=") + strlen(ctx->request_id) +
           strlen("&accessKeyId=") + strlen(access_key_id) +
           strlen("&accessTimestamp=") + strlen(ctx->timestamp) +
           strlen("&accessNonce=") + strlen(ctx->nonce) +
           strlen("&accessVersion=") + strlen(version) +
           strlen("&accessSign=") + strlen(ctx->signature) + 1;
}

/* 分配并拼接带签名的 WebSocket 查询参数串。 */
static char *auth_params_format_query(const auth_params_t *ctx, const char *access_key_id, const char *botid,
                                      const char *version)
{
    /* 记录包含固定字段、各动态字段和结尾空字符的查询字符串总长度。 */
    size_t params_len = auth_params_query_len(ctx, access_key_id, botid, version);

    /* 按计算长度分配用于拼接 WebSocket 查询参数的缓冲区。 */
    char *params = (char *)app_mem_alloc(params_len);

    /* 查询参数缓冲区分配失败时，返回空指针表示构造失败。 */
    if (!params)
    {
        joyinside_log_err(TAG, "Auth params: OOM");
        return NULL;
    }
    memset(params, 0x00, params_len);

    snprintf(params,
             params_len,
             "?interruptCleanAsrBuf=true&feature=AUDIO_BOOK_V2"
             "&botId=%s&sessionId=%s&requestId=%s&accessKeyId=%s"
             "&accessTimestamp=%s&accessNonce=%s&accessVersion=%s&accessSign=%s",
             botid,
             ctx->session_id,
             ctx->request_id,
             access_key_id,
             ctx->timestamp,
             ctx->nonce,
             version,
             ctx->signature);
    return params;
}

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

    /* 中间结果按原实现一样先全部归零，随机数、时间戳和签名按序填入。 */
    auth_params_t ctx;
    memset(&ctx, 0, sizeof(ctx));

    /* 第 1 步：随机数、时间戳与签名。 */
    if (auth_params_make_signature(&ctx, access_key_id, access_key_secret, botid, access_sign) != 0)
    {
        return NULL;
    }

    /* 第 2 步：请求标识与会话标识。 */
    if (auth_params_make_session_id(&ctx) != 0)
    {
        return NULL;
    }

    /* 收尾：拼接查询参数串。 */
    return auth_params_format_query(&ctx, access_key_id, botid, version);
}
