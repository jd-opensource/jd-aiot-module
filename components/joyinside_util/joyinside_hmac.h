/*
 * joyinside_hmac.h — HMAC/hex helpers shared across cloud services.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "joyinside_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  HMAC-SHA256 sign (output is 32 raw bytes).
 *
 * @param[in]  key       HMAC key
 * @param[in]  key_len   Key length
 * @param[in]  data      Message to sign
 * @param[in]  data_len  Message length
 * @param[out] output    32-byte digest buffer
 *
 * @return JOYINSIDE_OK on success
 */
joyinside_err_t hmac_sha256_sign(const unsigned char *key, size_t key_len,
                                 const unsigned char *data, size_t data_len, uint8_t *output);

/**
 * @brief  Lowercase-hex encode a byte buffer into a freshly malloc'd string.
 *
 * @param[in]  bytes   Input bytes
 * @param[in]  length  Number of bytes
 *
 * @return malloc'd NUL-terminated hex string (caller frees), or NULL on OOM/bad-arg
 */
char *bytes_to_hex(const uint8_t *bytes, int length);

#ifdef __cplusplus
}
#endif
