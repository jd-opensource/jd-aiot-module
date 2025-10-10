#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "esp_err.h"
#include "cJSON.h"
#include "mbedtls/md.h"

#include "hal_http.h"
#include "dev_info.h"
#include "hal_log.h"
#include "ws_params.h"
#include "global.h"

/**
 * 签名算法文档地址：https://joyspace.jd.com/pages/Kf5uIHskHlW2ymSbZ86a
 * 
 */

#define GET_CERT_TOKEN_TEST_URL "http://beta-api.m.jd.com/api?functionId=V1_xiot_getCert&appid=jdsmart-device-iot&t=%s&sign=%s"
// #define GET_CERT_TOKEN_URL "http://beta-api.m.jd.com/api?functionId=V1_xiot_getCert&appid=jdsmart-device-iot&t=%s&sign=%s"

#define SECRET_KEY "400bd242e7c543b2a99ef4619fa3e3c5"
#define SECRET_KEY_LEN 32
#define SECRET_KEY_BINARY_LEN 16  // 32个十六进制字符 = 16字节

esp_err_t hmac_sha256_sign(const unsigned char *key, size_t key_len, const unsigned char *data, size_t data_len, uint8_t *output)
{
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    const mbedtls_md_info_t *md_info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (md_info == NULL) {
        hal_log_err("Failed to get MD info for SHA256");
        return ESP_ERR_INVALID_ARG;
    }

    mbedtls_md_setup(&ctx, md_info, 1);
    int ret = mbedtls_md_hmac_starts(&ctx, key, key_len);
    if (ret != 0) {
        hal_log_err("HMAC start failed with error code: %d", ret);
        mbedtls_md_free(&ctx);
        return ESP_FAIL;
    }

    ret = mbedtls_md_hmac_update(&ctx, data, data_len);
    if (ret != 0) {
        hal_log_err("HMAC update failed with error code: %d", ret);
        mbedtls_md_free(&ctx);
        return ESP_FAIL;
    }

    ret = mbedtls_md_hmac_finish(&ctx, output);
    if (ret != 0) {
        hal_log_err("HMAC finish failed with error code: %d", ret);
        mbedtls_md_free(&ctx);
        return ESP_FAIL;
    }

    mbedtls_md_free(&ctx);
    return ESP_OK;
}

char* bytes_to_hex(const uint8_t* bytes, int length) {
    if(!bytes || length <= 0) return NULL;
    
    const char* hex_chars = "0123456789abcdef";
    char* hex_string = malloc(length * 2 + 1);
    
    if(!hex_string) return NULL;
    
    for(int i = 0; i < length; i++) {
        hex_string[i * 2] = hex_chars[(bytes[i] >> 4) & 0x0F];
        hex_string[i * 2 + 1] = hex_chars[bytes[i] & 0x0F];
    }
    hex_string[length * 2] = '\0';
    
    return hex_string;
}

static int get_cert_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    hal_log_warn("%s", (char *)buf);
    cJSON *root = cJSON_ParseWithLengthOpts((const char *)buf, len, NULL, 0);
    if (root == NULL || !cJSON_IsObject(root)) {
        hal_log_err("Failed to parse JSON");
        return -1;
    }

    cJSON *code = cJSON_GetObjectItem(root, "code");
    if (code == NULL || !cJSON_IsString(code)) {
        hal_log_err("Failed to get code field");
        cJSON_Delete(root);
        return -1;
    }
    
    const char *code_value = cJSON_GetStringValue(code);
    if (strcmp(code_value, "SUCCESS") != 0) {
        hal_log_err("Response code is not SUCCESS: %s", code_value);
        cJSON_Delete(root);
        return -1;
    }
    
    if (strcmp(code_value, "SUCCESS") != 0) {
        cJSON *message = cJSON_GetObjectItem(root, "message");
        if (message != NULL && cJSON_IsString(message)) {
            char *message_value = cJSON_GetStringValue(message);
            hal_log_err("Response message: %s", message_value);
        } else {
            hal_log_err("Failed to get message field");
        }
        return -1;
    }

    cJSON *data = cJSON_GetObjectItem(root, "data");
    if (data == NULL || !cJSON_IsObject(data)) {
        hal_log_err("Failed to get data field");
        cJSON_Delete(root);
        return -1;
    }
    
    cJSON *did = cJSON_GetObjectItem(data, "did");
    if (did != NULL && cJSON_IsString(did)) {
        const char *did_value = cJSON_GetStringValue(did);
        if (did_value != NULL) {
            set_dev_did(did_value);
            hal_log_info("Device ID updated: %s", did_value);
        }
    }
    
    cJSON *device_cert = cJSON_GetObjectItem(data, "deviceCertificate");
    if (device_cert != NULL && cJSON_IsString(device_cert)) {
        const char *cert_value = cJSON_GetStringValue(device_cert);
        if (cert_value != NULL) {
            set_dev_cert(cert_value);
            hal_log_info("Device certificate received (length: %d)", strlen(cert_value));
        }
    } else {
        hal_log_err("Failed to get deviceCertificate field");
        cJSON_Delete(root);
        return -1;
    }
    
    cJSON *private_key = cJSON_GetObjectItem(data, "privateKey");
    if (private_key != NULL && cJSON_IsString(private_key)) {
        const char *key_value = cJSON_GetStringValue(private_key);
        if (key_value != NULL) {
            set_private_key(key_value);
            hal_log_info("Private key received (length: %d)", strlen(key_value));
        }
    } else {
        hal_log_err("Failed to get privateKey field");
        cJSON_Delete(root);
        return -1;
    }
    
    hal_log_info("Certificate retrieval completed successfully");
    cJSON_Delete(root);
    return 0;
}

#define CERT_POST_BODY(buf, len, cert_token) \
    do { \
        snprintf((buf), (len), "{\"certToken\":\"%s\"}", (cert_token)); \
    } while(0)
#define CERT_POST_APPID_TEST         "jdsmart-device-iot"
#define CERT_POST_FUNCTIONID_TEST    "V1_xiot_getCert"
#define SIGNATURE_BUFFER_SIZE        1024
#define POST_BODY_BUFFER_SIZE        128

#define TIMESTAMP_STRING_LEN_MS 21

int get_cert(const char *cert_token)
{
    // 输入参数验证
    if (cert_token == NULL) {
        hal_log_err("cert_token参数不能为空");
        return -3;
    }
    
    if (strlen(cert_token) == 0) {
        hal_log_err("cert_token不能为空字符串");
        return -4;
    }

    char *secret_key = strdup(SECRET_KEY);
    hal_log_err("secret_key: %s", secret_key);

    const char *appid = CERT_POST_APPID_TEST;
    const char *functionid = CERT_POST_FUNCTIONID_TEST;

    char post_body[POST_BODY_BUFFER_SIZE];
    CERT_POST_BODY(post_body, sizeof(post_body), cert_token);

    uint64_t timestamp = get_timestamp_ms();
    
    char timestamp_str[TIMESTAMP_STRING_LEN_MS] = {0x00};
    snprintf(timestamp_str, sizeof(timestamp_str)-1, "%llu", (unsigned long long)timestamp);
    hal_log_info("Using timestamp: %s", timestamp_str);

    // char buff[SIGNATURE_BUFFER_SIZE] = {0x00};
    char *buff = calloc(1, SIGNATURE_BUFFER_SIZE);
    memset(buff, 0x00, SIGNATURE_BUFFER_SIZE); 
    snprintf(buff, SIGNATURE_BUFFER_SIZE, "%s&%s&%s&%s", appid, post_body, functionid, timestamp_str);
    hal_log_err("buff:%s", buff);

    uint8_t output[32];
    esp_err_t err = hmac_sha256_sign((const unsigned char *)secret_key, strlen(secret_key), (const unsigned char *)buff, strlen(buff), output);
    if (err != ESP_OK) {
        hal_log_err("HMAC sign failed, error code: %d", err);
        return -1;
    }
    free(secret_key);
    free(buff);
    
    hal_log_hex_info(output, sizeof(output));
    
    char *sign = bytes_to_hex(output, sizeof(output));
    if (sign == NULL) {
        hal_log_err("Failed to convert bytes to hex");
        return -2;
    }
    
    hal_log_info("sign success: %s", sign);

    char *url = calloc(1, 1024);
    memset(url, 0x00, 1024);
    snprintf(url, 1024, GET_CERT_TOKEN_TEST_URL, timestamp_str, sign);
    hal_http_post(url, 0, NULL, post_body, strlen(post_body), get_cert_recv_cb, NULL);

    free(sign);
    return 0;
}

#define POST_BOTID_TOCKEN_TEST_URL      "https://joy-inside-api.jd.com/op/bot/register"
#define POST_BOTID_CONTENT_TYPE         "application/json;charset=UTF-8"


#define TEST_VENDOR_ID          "200030"
#define TEST_APP_ID             "10108"
#define TEST_ACCESS_KEY         "8667e609358e4370b56a1b15"
#define TEST_BOTID_SECRET_KEY   "8cff58a4286c404695f8765721d835d3"

#define VENDOR_ID               "100042"
#define APP_ID                  "10068"
#define ACCESS_KEY              "9bd7f169bb504ceab47abcbd"
#define BOTID_SECRET_KEY        "b180714bfac149c699ca8a3bc1d7324a"

#define ACCESS_VERSION          "V2"
#define DEVICE_TYPE             "PHYSICAL_ROBOT"
#define DEV_NAME                "新飞空调"

#define TIMESTAMP_STRING_LEN_SEC 10

#define TEST_ENV            1

static int post_botid_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    return 0;
}

int post_botid()
{
    char *secret_key = NULL;
    
    uint32_t timestamp = hal_timestamp_get();
    char timestamp_str[TIMESTAMP_STRING_LEN_SEC] = {0x00};
    snprintf(timestamp_str, sizeof(timestamp_str) - 1, "%lu", timestamp);
    hal_log_info("Using timestamp: %s", timestamp_str);

    char *buff = calloc(1, SIGNATURE_BUFFER_SIZE);
    memset(buff, 0x00, SIGNATURE_BUFFER_SIZE);
    if (TEST_ENV) {
        secret_key = strdup(TEST_BOTID_SECRET_KEY);
        snprintf(buff, SIGNATURE_BUFFER_SIZE, "%s&%s&%s&%s&%s&%s&%s&%s", TEST_ACCESS_KEY, timestamp_str, ACCESS_VERSION, TEST_APP_ID, get_did(), DEV_NAME, DEVICE_TYPE, TEST_VENDOR_ID);
    } else {
        secret_key = strdup(BOTID_SECRET_KEY);
        snprintf(buff, SIGNATURE_BUFFER_SIZE, "%s&%s&%s&%s&%s&%s&%s&%s", ACCESS_KEY, timestamp_str, ACCESS_VERSION, APP_ID, get_did(), DEV_NAME, DEVICE_TYPE, VENDOR_ID);
    }
    hal_log_err("buff:%s", buff);
    uint8_t output[32];
    esp_err_t err = hmac_sha256_sign((const unsigned char *)secret_key, strlen(secret_key), (const unsigned char *)buff, strlen(buff), output);
    if (err != ESP_OK) {
        hal_log_err("HMAC sign failed, error code: %d", err);
        goto exit;
    }

    hal_log_hex_info(output, sizeof(output));
    // char *sign = bytes_to_hex(output, sizeof(output));
    // if (sign == NULL) {
    //     hal_log_err("failed to covert bytes to hex");
    //     goto exit;
    // }
    // hal_log_info("sign success: %s", sign);

    // char *url = calloc(1, 1024);
    // memset(url, 0x00, 1024);
    // snprintf(url, 1024, )
    // hal_http_post(url, 0, NULL, post_body, strlen(post_body), post_botid_recv_cb, NULL);


exit:
    // if (sign) {
    //     free(sign);
    //     sign = NULL;
    // }
    if (secret_key) {
        free(secret_key);
        secret_key = NULL;
    }
    if (buff) {
        free(buff);
        buff = NULL;
    }
    return -1;
}




