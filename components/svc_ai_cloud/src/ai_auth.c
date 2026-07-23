#include "ai_auth.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

#include "esp_log.h"
#include "mbedtls/md.h"
#include "mbedtls/md5.h"
#include "cJSON.h"

#include "app_mem.h"
#include "svc_dev_info.h"
#include "joyinside_time.h"
#include "http_util.h"

#define AI_AUTH_JSON_BUF     1024
#define AI_AUTH_RETRY_MAX    3
#define AI_AUTH_HEX_MD5_LEN  33   /* 32 hex chars + NUL */

#define AI_AUTH_GET_TOKEN_URL     "https://joyinside.jd.com/auth/getToken"
#define AI_AUTH_GET_TOKEN_HEADER  "Content-Type: application/json"
#define AI_AUTH_DEVICE_REGISTER   "https://joyinside.jd.com/device/register"

static const char *TAG = "ai_auth";

static int md5_hex(const char *data, int len, char hash[AI_AUTH_HEX_MD5_LEN])
{
    unsigned char digest[16] = {0};
    mbedtls_md5_context ctx;
    mbedtls_md5_init(&ctx);
    mbedtls_md5_starts(&ctx);
    mbedtls_md5_update(&ctx, (const unsigned char *)data, len);
    mbedtls_md5_finish(&ctx, digest);
    mbedtls_md5_free(&ctx);
    for (int i = 0; i < 16; i++) {
        sprintf(hash + (i * 2), "%02x", digest[i]);
    }
    hash[32] = '\0';
    return 0;
}

static int compare_keys(const void *a, const void *b)
{
    const char **ia = (const char **)a;
    const char **ib = (const char **)b;
    return strcmp(*ia, *ib);
}

/* HMAC-MD5 over the sorted "key=value&..." parameter string, keyed by the
   access-key secret. Kept byte-for-byte identical to the legacy signature so
   the cloud accepts it; botId NULL selects the 4-field getToken variant. */
static int cloud_signature(char *access_key_id, char *access_key_secret, char *access_nonce,
                           char *access_timestamp, char *bot_id, char hexdigest[33])
{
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

    for (i = 0; i < calc_count; i++) {
        lower_keys[i] = strdup(keys[i]);
        if (!lower_keys[i]) {
            ret = -2;
            goto finish;
        }
        for (p = lower_keys[i]; *p; p++) {
            *p = tolower((unsigned char)*p);
        }
        max_len += strlen(keys[i]) + strlen(values[i]) + 2;
    }

    qsort(lower_keys, calc_count, sizeof(char *), compare_keys);

    joint_str = (char *)malloc(max_len);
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
        sprintf(hexdigest + 2 * i, "%02x", digest[i]);
    }
    hexdigest[32] = '\0';

finish_md:
    mbedtls_md_free(&ctx);

finish:
    for (i = 0; i < calc_count; i++) {
        if (lower_keys[i]) {
            free(lower_keys[i]);
        }
    }
    if (joint_str) {
        free(joint_str);
    }
    return ret;
}

static int request_botid_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    (void)param;
    (void)offset;
    (void)content_length;
    int ret = 0;
    cJSON *root = cJSON_Parse((char *)buf);
    if (!root) {
        ESP_LOGE(TAG, "botid response not JSON");
        return 0;
    }
    cJSON *state = cJSON_GetObjectItem(root, "state");
    if (!state || !cJSON_IsString(state) || !state->valuestring ||
        strncmp(state->valuestring, "SUCCESS", strlen(state->valuestring)) != 0) {
        ESP_LOGE(TAG, "botid response state not SUCCESS");
        ret = -1;
        goto out;
    }
    cJSON *data = cJSON_GetObjectItem(root, "data");
    if (!data || !cJSON_IsString(data) || !data->valuestring) {
        ESP_LOGE(TAG, "botid response missing data");
        ret = -1;
        goto out;
    }
    if (dev_info_set(KV_JOYINSIDE_BOTID, data->valuestring, (int)strlen(data->valuestring)) != ESP_OK) {
        ESP_LOGW(TAG, "Save botid failed");
        ret = -1;
        goto out;
    }
    ESP_LOGI(TAG, "Save botid success");

out:
    cJSON_Delete(root);
    return (ret == 0) ? len : 0;
}

static int get_token_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    (void)offset;
    (void)content_length;
    const char *did = (const char *)param;
    int ret = 0;
    char *header = NULL;
    char *request_json = NULL;

    cJSON *root = cJSON_Parse((char *)buf);
    if (!root) {
        ESP_LOGE(TAG, "getToken response not JSON");
        return -1;
    }
    cJSON *token = cJSON_GetObjectItem(root, "accessToken");
    if (!token || !cJSON_IsString(token) || !token->valuestring) {
        ESP_LOGE(TAG, "getToken response missing accessToken");
        ret = -1;
        goto out;
    }

    char appid[32] = {0};
    char vendorid[32] = {0};
    if (dev_info_get(KV_JOYINSIDE_APPID, appid, sizeof(appid)) != ESP_OK) {
        ESP_LOGE(TAG, "getToken: appid missing");
        ret = -1;
        goto out;
    }
    if (dev_info_get(KV_JOYINSIDE_VENDORID, vendorid, sizeof(vendorid)) != ESP_OK) {
        ESP_LOGE(TAG, "getToken: vendorid missing");
        ret = -1;
        goto out;
    }

    header = (char *)app_mem_alloc_psram(AI_AUTH_JSON_BUF);
    request_json = (char *)app_mem_alloc_psram(AI_AUTH_JSON_BUF);
    if (!header || !request_json) {
        ESP_LOGE(TAG, "getToken: OOM");
        ret = -1;
        goto out;
    }

    snprintf(header, AI_AUTH_JSON_BUF,
             "Authorization: Bearer %s\r\n"
             "Content-Type: application/json; charset=utf-8", token->valuestring);

    char did_md5[AI_AUTH_HEX_MD5_LEN] = {0};
    if (did && did[0]) {
        md5_hex(did, (int)strlen(did), did_md5);
    }
    snprintf(request_json, AI_AUTH_JSON_BUF,
             "{\"appId\": \"%s\",\"deviceId\":\"%s#%s\","
             "\"type\":\"PHYSICAL_ROBOT\",\"vendorId\":\"%s\","
             "\"name\":\"JD_AIoT\"}", appid, did ? did : "", did_md5, vendorid);

    ret = http_util_post(AI_AUTH_DEVICE_REGISTER, header, request_json,
                         (int)strlen(request_json), request_botid_cb, NULL);
    ret = (ret == 0) ? len : -1;

out:
    if (header) {
        app_mem_free(header);
    }
    if (request_json) {
        app_mem_free(request_json);
    }
    cJSON_Delete(root);
    return ret;
}

static int request_botid(char *access_key_id, char *access_key_secret, const char *did, char *vendorid)
{
    char *buf = (char *)app_mem_alloc_psram(AI_AUTH_JSON_BUF);
    if (!buf) {
        ESP_LOGE(TAG, "request botid: OOM");
        return -1;
    }
    char timestamp_str[32] = {0};
    char nonce[33] = {0};
    char sign[33] = {0};

    joyinside_timestamp_ms_str(timestamp_str);
    joyinside_random_string(nonce, sizeof(nonce) - 1);

    if (cloud_signature(access_key_id, access_key_secret, nonce, timestamp_str, NULL, sign) != 0) {
        ESP_LOGE(TAG, "request botid: signature failed");
        app_mem_free(buf);
        return -1;
    }

    snprintf(buf, AI_AUTH_JSON_BUF,
             "{\"accessVersion\":\"V2\",\"accessTimestamp\":\"%s\","
             "\"accessNonce\":\"%s\",\"accessKeyId\":\"%s\",\"accessSign\":\"%s\","
             "\"vendorId\":\"%s\"}",
             timestamp_str, nonce, access_key_id, sign, vendorid);

    int ret = http_util_post(AI_AUTH_GET_TOKEN_URL, AI_AUTH_GET_TOKEN_HEADER, buf,
                             (int)strlen(buf), get_token_cb, (void *)did);
    app_mem_free(buf);
    return ret;
}

esp_err_t ai_auth_ensure_botid(void)
{
    char botid[64] = {0};
    if (dev_info_get(KV_JOYINSIDE_BOTID, botid, sizeof(botid)) == ESP_OK && strlen(botid) > 0) {
        ESP_LOGI(TAG, "botid already provisioned");
        return ESP_OK;
    }

    char ak_id[64] = {0};
    char ak_secret[64] = {0};
    char vendorid[32] = {0};
    char did[64] = {0};
    if (dev_info_get(KV_JOYINSIDE_AK_ID, ak_id, sizeof(ak_id)) != ESP_OK ||
        dev_info_get(KV_JOYINSIDE_AK_SECRET, ak_secret, sizeof(ak_secret)) != ESP_OK ||
        dev_info_get(KV_JOYINSIDE_VENDORID, vendorid, sizeof(vendorid)) != ESP_OK ||
        dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK) {
        ESP_LOGE(TAG, "Ensure botid failed: missing identity keys");
        return ESP_ERR_INVALID_STATE;
    }

    for (int i = 0; i < AI_AUTH_RETRY_MAX; i++) {
        if (request_botid(ak_id, ak_secret, did, vendorid) == 0) {
            break;
        }
        ESP_LOGW(TAG, "Request botid attempt %d failed", i + 1);
    }

    if (dev_info_get(KV_JOYINSIDE_BOTID, botid, sizeof(botid)) != ESP_OK || strlen(botid) == 0) {
        ESP_LOGE(TAG, "Ensure botid failed: botid not obtained");
        return ESP_FAIL;
    }
    return ESP_OK;
}
