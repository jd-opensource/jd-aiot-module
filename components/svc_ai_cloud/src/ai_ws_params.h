/*
 * ai_ws_params.h — AI dialog WebSocket URL parameter builder (svc_ai_cloud internal).
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Build the query-string of WebSocket auth params for the AI dialog URL
 *
 * @note   Only version "V2" is supported. Generates nonce/timestamp/requestId/
 *         sessionId and the HMAC signature over them.
 *
 * @param[in]   access_key_id      Access key id
 * @param[in]   access_key_secret  Access key secret
 * @param[in]   botid              Bot id
 * @param[in]   version            Auth version (must be "V2")
 * @param[out]  access_sign        33-byte buffer receiving the signature
 *
 * @return malloc'd query string (caller frees), or NULL on error
 */
char *ai_ws_generate_auth_params(const char *access_key_id, const char *access_key_secret,
                                 const char *botid, const char *version, char access_sign[33]);

#ifdef __cplusplus
}
#endif
