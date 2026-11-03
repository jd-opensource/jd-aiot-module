/* AI 云端签名辅助：HMAC-MD5 请求签名和 MD5 十六进制摘要。 */

#pragma once

#ifdef __cplusplus
extern "C"
{
#endif

    int ai_crypto_signature(char *access_key_id,
                            char *access_key_secret,
                            char *access_nonce,
                            char *access_timestamp,
                            char *bot_id,
                            char hexdigest[33]);

    int ai_crypto_md5_hex(const char *data, int len, char hash[33]);

#ifdef __cplusplus
}
#endif
