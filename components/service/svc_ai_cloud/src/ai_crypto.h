/*
 * ai_crypto.h — AI cloud signature helpers (svc_ai_cloud internal).
 *
 * HMAC-MD5 request signing and MD5 hex digest, shared by the botid auth chain
 * (ai_auth) and the WebSocket URL builder (ai_ws_params).
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  HMAC-MD5 signature over the sorted "key=value&..." parameter string
 *
 * @note   Keyed by access_key_secret. Byte-for-byte compatible with the cloud's
 *         expected V2 signature. bot_id NULL selects the 4-field getToken
 *         variant; non-NULL adds botId for the WebSocket handshake.
 *
 * @param[in]   access_key_id      Access key id
 * @param[in]   access_key_secret  Access key secret (HMAC key)
 * @param[in]   access_nonce       Random nonce
 * @param[in]   access_timestamp   Millisecond timestamp string
 * @param[in]   bot_id             Bot id, or NULL for the getToken variant
 * @param[out]  hexdigest          33-byte buffer: 32 hex chars + NUL
 *
 * @return 0 on success; negative on argument/allocation/mbedtls failure
 */
int ai_crypto_signature(char *access_key_id, char *access_key_secret, char *access_nonce,
                        char *access_timestamp, char *bot_id, char hexdigest[33]);

/**
 * @brief  Lowercase-hex MD5 of a buffer
 *
 * @param[in]   data  Input bytes
 * @param[in]   len   Input length
 * @param[out]  hash  33-byte buffer: 32 hex chars + NUL
 *
 * @return 0 on success
 */
int ai_crypto_md5_hex(const char *data, int len, char hash[33]);

#ifdef __cplusplus
}
#endif
