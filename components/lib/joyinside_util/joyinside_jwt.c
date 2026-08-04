/*
 * joyinside_jwt.c — HS256 JWT. See joyinside_jwt.h.
 *
 * Faithful clean-room port of the reference xiot_jwt_calculation
 * (temp_code/main/joyinside_ai_cloud/jwt.c): self-contained base64url encoder
 * (no padding, '-'/'_' alphabet) + HMAC-SHA256 over "b64url(header).b64url(payload)".
 */

#include "joyinside_jwt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "joyinside_log.h"
#include "joyinside_time.h"
#include "joyinside_hmac.h"

static const char *TAG = "jwt";

#define JWT_HEADER        "{\"typ\":\"JWT\",\"alg\":\"HS256\"}"
#define JWT_PAYLOAD_SIZE  128
#define JWT_SIG_SIZE      32   /* HMAC-SHA256 digest length */

/* Base64Url alphabet ('-'/'_' for '+'/'/'), no '=' padding — 1:1 with reference. */
static const char base64url_table[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

/* Returns a malloc'd NUL-terminated base64url string (caller frees), or NULL. */
static char *base64url_encode(const unsigned char *input, size_t input_len)
{
    if (input == NULL) {
        return NULL;
    }
    size_t output_size = ((input_len + 2) / 3) * 4 + 1;
    char *output = (char *)malloc(output_size);
    if (output == NULL) {
        return NULL;
    }

    size_t i = 0, j = 0;
    for (; i + 2 < input_len; i += 3) {
        unsigned char b1 = input[i], b2 = input[i + 1], b3 = input[i + 2];
        output[j++] = base64url_table[b1 >> 2];
        output[j++] = base64url_table[((b1 & 0x03) << 4) | (b2 >> 4)];
        output[j++] = base64url_table[((b2 & 0x0F) << 2) | (b3 >> 6)];
        output[j++] = base64url_table[b3 & 0x3F];
    }
    if (i < input_len) {
        unsigned char b1 = input[i];
        if (i + 1 == input_len) {
            output[j++] = base64url_table[b1 >> 2];
            output[j++] = base64url_table[(b1 & 0x03) << 4];
        } else {
            unsigned char b2 = input[i + 1];
            output[j++] = base64url_table[b1 >> 2];
            output[j++] = base64url_table[((b1 & 0x03) << 4) | (b2 >> 4)];
            output[j++] = base64url_table[(b2 & 0x0F) << 2];
        }
    }
    output[j] = '\0';
    return output;
}

int joyinside_jwt_hs256(const char *did, const char *device_token,
                        char *jwt_out, size_t jwt_out_cap)
{
    if (did == NULL || device_token == NULL || jwt_out == NULL ||
        jwt_out_cap < JOYINSIDE_JWT_BUFFER_SIZE) {
        joyinside_log_err(TAG, "jwt: bad args");
        return -1;
    }

    int rc = -1;
    char *header_b64 = NULL;
    char *payload_b64 = NULL;
    char *sig_b64 = NULL;

    header_b64 = base64url_encode((const unsigned char *)JWT_HEADER, strlen(JWT_HEADER));
    if (!header_b64) {
        goto exit;
    }

    char payload[JWT_PAYLOAD_SIZE] = {0};
    /* did 来自配网数据, 不可信: JSON 特殊字符会破坏 payload 结构,
       使签名输入与云端不一致 -> 鉴权失败。拒绝而非转义 (review J2)。 */
    if (strchr(did, '"') || strchr(did, '\\')) {
        joyinside_log_err(TAG, "jwt: did contains JSON special chars, reject");
        goto exit;
    }
    int plen = snprintf(payload, sizeof(payload),
                        "{\"did\":\"%s\",\"timestamp\": %llu}",
                        did, (unsigned long long)joyinside_get_timestamp_sec());
    if (plen <= 0 || plen >= (int)sizeof(payload)) {
        joyinside_log_err(TAG, "jwt: payload truncated (%d)", plen);
        goto exit;
    }
    payload_b64 = base64url_encode((const unsigned char *)payload, strlen(payload));
    if (!payload_b64) {
        goto exit;
    }

    /* Signing input = "b64url(header).b64url(payload)". */
    int siglen = snprintf(jwt_out, jwt_out_cap, "%s.%s", header_b64, payload_b64);
    if (siglen <= 0 || siglen >= (int)jwt_out_cap) {
        joyinside_log_err(TAG, "jwt: signing input truncated (%d)", siglen);
        goto exit;
    }

    uint8_t sig[JWT_SIG_SIZE];
    if (hmac_sha256_sign((const unsigned char *)device_token, strlen(device_token),
                         (const unsigned char *)jwt_out, strlen(jwt_out), sig) != ESP_OK) {
        joyinside_log_err(TAG, "jwt: hmac_sha256_sign failed");
        goto exit;
    }
    sig_b64 = base64url_encode(sig, sizeof(sig));
    if (!sig_b64) {
        goto exit;
    }

    /* Append ".b64url(signature)". */
    int len = (int)strlen(jwt_out);
    int r = snprintf(jwt_out + len, jwt_out_cap - len, ".%s", sig_b64);
    if (r <= 0 || r >= (int)(jwt_out_cap - len)) {
        joyinside_log_err(TAG, "jwt: assembled token truncated");
        goto exit;
    }
    rc = 0;

exit:
    free(header_b64);
    free(payload_b64);
    free(sig_b64);
    return rc;
}
