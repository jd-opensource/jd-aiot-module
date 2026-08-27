#include "ai_crypto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

#include "mbedtls/md.h"
#include "mbedtls/md5.h"

#include "app_mem.h"

int ai_crypto_md5_hex(const char *data, int len, char hash[33])
{
    /* 计算 MD5 并输出小写十六进制摘要。 */
    unsigned char digest[16] = {0};
    mbedtls_md5_context ctx;
    mbedtls_md5_init(&ctx);
    mbedtls_md5_starts(&ctx);
    mbedtls_md5_update(&ctx, (const unsigned char *)data, len);
    mbedtls_md5_finish(&ctx, digest);
    mbedtls_md5_free(&ctx);
    for (int i = 0; i < 16; i++) {
        snprintf(hash + (i * 2), 33 - (i * 2), "%02x", digest[i]);
    }
    hash[32] = '\0';
    return 0;
}

static int compare_keys(const void *a, const void *b)
{
    /* 按字符串字典序比较参数键。 */
    const char **ia = (const char **)a;
    const char **ib = (const char **)b;
    return strcmp(*ia, *ib);
}

int ai_crypto_signature(char *access_key_id, char *access_key_secret, char *access_nonce,
                        char *access_timestamp, char *bot_id, char hexdigest[33])
{
    /* 校验必需参数并确定参与签名的字段。 */
    if (!access_key_id || !access_key_secret || !access_nonce || !access_timestamp) {
        return -1;
    }
    int calc_count = bot_id ? 5 : 4;

    char *keys[] = {"accessVersion", "accessTimestamp", "accessNonce", "accessKeyId", "botId"};
    char *values[5];
    char *lower_keys[5] = {0};
    char *joint_str = NULL;
    char *p = NULL;
    int max_len = 0;
    int ret = 0;
    int i;
    int j;

    values[0] = "V2";
    values[1] = access_timestamp;
    values[2] = access_nonce;
    values[3] = access_key_id;
    values[4] = bot_id;

    /* 规范化并排序字段名，拼接待签名串。 */
    for (i = 0; i < calc_count; i++) {
        lower_keys[i] = (char *)app_mem_alloc(strlen(keys[i]) + 1);
        if (!lower_keys[i]) {
            ret = -2;
            goto finish;
        }
        strcpy(lower_keys[i], keys[i]);
        for (p = lower_keys[i]; *p; p++) {
            *p = tolower((unsigned char)*p);
        }
        max_len += strlen(keys[i]) + strlen(values[i]) + 2;
    }

    qsort(lower_keys, calc_count, sizeof(char *), compare_keys);

    joint_str = (char *)app_mem_alloc(max_len);
    if (!joint_str) {
        ret = -2;
        goto finish;
    }
    memset(joint_str, 0x00, max_len);

    for (i = 0; i < calc_count; i++) {
        for (j = 0; j < calc_count; j++) {
            if (strcasecmp(keys[j], lower_keys[i]) == 0) {
                snprintf(joint_str + strlen(joint_str), max_len - strlen(joint_str),
                         "%s=%s", lower_keys[i], values[j]);
                if (i < (calc_count - 1)) {
                    joint_str[strlen(joint_str)] = '&';
                }
                break;
            }
        }
    }

    /* 使用密钥执行 HMAC-MD5 并编码摘要。 */
    unsigned char digest[16];
    mbedtls_md_context_t ctx;
    const mbedtls_md_info_t *md_info;

    mbedtls_md_init(&ctx);
    md_info = mbedtls_md_info_from_type(MBEDTLS_MD_MD5);
    if (mbedtls_md_setup(&ctx, md_info, 1) != 0) {
        ret = -3;
        goto finish_md;
    }
    if (mbedtls_md_hmac_starts(&ctx, (const unsigned char *)access_key_secret,
                               strlen(access_key_secret)) != 0) {
        ret = -4;
        goto finish_md;
    }
    if (mbedtls_md_hmac_update(&ctx, (const unsigned char *)joint_str, strlen(joint_str)) != 0) {
        ret = -5;
        goto finish_md;
    }
    if (mbedtls_md_hmac_finish(&ctx, digest) != 0) {
        ret = -6;
        goto finish_md;
    }
    for (i = 0; i < 16; i++) {
        snprintf(hexdigest + 2 * i, 33 - (2 * i), "%02x", digest[i]);
    }
    hexdigest[32] = '\0';

finish_md:
    mbedtls_md_free(&ctx);

finish:
    /* 统一释放签名过程中的动态缓冲。 */
    for (i = 0; i < calc_count; i++) {
        if (lower_keys[i]) {
            app_mem_free(lower_keys[i]);
        }
    }
    if (joint_str) {
        app_mem_free(joint_str);
    }
    return ret;
}
