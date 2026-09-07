#include "ai_ws_params.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "joyinside_log.h"
#include "joyinside_time.h"

#include "app_mem.h"
#include "ai_crypto.h"

#define WS_NONCE_LEN       16
#define WS_TIMESTAMP_LEN   32

static const char *TAG = "ai_ws_params";

/* 生成 V2 WebSocket 鉴权查询参数及签名。 */
char *ai_ws_generate_auth_params(const char *access_key_id, const char *access_key_secret,
                                 const char *botid, const char *version, char access_sign[33])
{
    /* 校验鉴权参数和协议版本。 */
    if (!version || !access_key_id || !access_key_secret || !botid) {
        joyinside_log_err(TAG, "Auth params: NULL argument");
        return NULL;
    }
    if (strcasecmp(version, "V2") != 0) {
        joyinside_log_err(TAG, "Auth params: unsupported version '%s' (only V2)", version);
        return NULL;
    }

    char *params = NULL;

    /* 生成随机数、时间戳和鉴权签名。 */
    char nonce[WS_NONCE_LEN + 1] = {0};
    if (joyinside_random_string(nonce, sizeof(nonce) - 1) != 0) {
        joyinside_log_err(TAG, "Auth params: nonce generation failed");
        return NULL;
    }

    char timestamp_str[WS_TIMESTAMP_LEN] = {0};
    joyinside_timestamp_ms_str(timestamp_str);

    char signature[33] = {0};
    if (ai_crypto_signature((char *)access_key_id, (char *)access_key_secret, nonce,
                            timestamp_str, (char *)botid, signature) != 0) {
        joyinside_log_err(TAG, "Auth params: signature failed");
        return NULL;
    }
    strncpy(access_sign, signature, strlen(signature));

    /* 生成请求标识并组合会话标识。 */
    char request_id[UUID_STRING_LEN + 1] = {0};
    if (uuid_generate(request_id) != 0) {
        joyinside_log_err(TAG, "Auth params: requestId generation failed");
        return NULL;
    }

    char session_id[UUID_STRING_LEN + WS_TIMESTAMP_LEN + 2] = {0};
    int session_id_len = strlen(request_id) + strlen(timestamp_str) + 2;
    snprintf(session_id, session_id_len, "%s-%s", request_id, timestamp_str);
    session_id[session_id_len - 1] = '\0';

    /* AUDIO_BOOK_V2 特性允许服务端推送有声书事件。 */
    size_t params_len = strlen("?interruptCleanAsrBuf=true&feature=AUDIO_BOOK_V2&botId=") + strlen(botid) +
                        strlen("&sessionId=") + strlen(session_id) +
                        strlen("&requestId=") + strlen(request_id) +
                        strlen("&accessKeyId=") + strlen(access_key_id) +
                        strlen("&accessTimestamp=") + strlen(timestamp_str) +
                        strlen("&accessNonce=") + strlen(nonce) +
                        strlen("&accessVersion=") + strlen(version) +
                        strlen("&accessSign=") + strlen(signature) + 1;

    /* 分配并拼接 WebSocket 查询参数。 */
    params = (char *)app_mem_alloc(params_len);
    if (!params) {
        joyinside_log_err(TAG, "Auth params: OOM");
        return NULL;
    }
    memset(params, 0x00, params_len);

    snprintf(params, params_len,
             "?interruptCleanAsrBuf=true&feature=AUDIO_BOOK_V2&botId=%s&sessionId=%s&requestId=%s&accessKeyId=%s"
             "&accessTimestamp=%s&accessNonce=%s&accessVersion=%s&accessSign=%s",
             botid, session_id, request_id, access_key_id,
             timestamp_str, nonce, version, signature);

    return params;
}
