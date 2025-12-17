#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <stdint.h>
#include "cJSON.h"
#include "mbedtls/md.h"

#include "joyinside_http.h"
#include "dev_info.h"
#include "http_auth.h"
#include "joyinside_log.h"
#include "joyinside_event.h"
#include "joyinside_time.h"
#include "state.h"

/**
 * 签名算法文档地址：https://joyspace.jd.com/pages/Kf5uIHskHlW2ymSbZ86a
 * 
 */

// #define POST_CERT_TOKEN_TEST_URL "http://beta-api.m.jd.com/api?functionId=V1_xiot_getCert&appid=jdsmart-device-iot&t=%s&sign=%s"
// #define POST_CERT_TOKEN_URL "https://api.m.jd.com/api?functionId=V1_xiot_getCert&appid=jdsmart-device-iot&t=%s&sign=%s"

#define POST_CERT_URL           "%s/&t=%s/&sign=%s"

#define SECRET_KEY "400bd242e7c543b2a99ef4619fa3e3c5"
#define SECRET_KEY_LEN 32
#define SECRET_KEY_BINARY_LEN 16  // 32个十六进制字符 = 16字节

// 静态变量用于缓存分块接收的数据
static char *g_cert_recv_buffer = NULL;
static int g_cert_recv_buffer_size = 0;
static int g_cert_recv_total_received = 0;

// 清理接收缓冲区的辅助函数
static void cleanup_cert_recv_buffer(void)
{
    if (g_cert_recv_buffer != NULL) {
        free(g_cert_recv_buffer);
        g_cert_recv_buffer = NULL;
        g_cert_recv_buffer_size = 0;
        g_cert_recv_total_received = 0;
        joyinside_log_info("Receive buffer cleaned up");
    }
}

static int get_cert_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    joyinside_log_debug("Received data: len=%d, offset=%d, content_length=%d", len, offset, content_length);
    joyinside_log_debug("Received chunk: %.*s", len, (char *)buf);

    // 处理分块数据接收
    if (content_length > 0) {
        // 第一次接收数据时初始化缓冲区
        if (g_cert_recv_buffer == NULL) {
            g_cert_recv_buffer_size = content_length + 1; // +1 for null terminator
            g_cert_recv_buffer = (char *)malloc(g_cert_recv_buffer_size);
            if (g_cert_recv_buffer == NULL) {
                joyinside_log_err("Failed to allocate memory for receive buffer (%d bytes)", g_cert_recv_buffer_size);
                return -1;
            }
            memset(g_cert_recv_buffer, 0, g_cert_recv_buffer_size);
            g_cert_recv_total_received = 0;
            joyinside_log_debug("Allocated receive buffer: %d bytes", g_cert_recv_buffer_size);
        }

        // 检查缓冲区空间是否足够
        if (g_cert_recv_total_received + len > content_length) {
            joyinside_log_err("Buffer overflow: received=%d, len=%d, content_length=%d",
                       g_cert_recv_total_received, len, content_length);
            cleanup_cert_recv_buffer();
            return -1;
        }

        // 将接收到的数据拷贝到缓冲区
        memcpy(g_cert_recv_buffer + g_cert_recv_total_received, buf, len);
        g_cert_recv_total_received += len;

        // 如果还有数据未接收完，继续等待
        if (g_cert_recv_total_received < content_length) {
            joyinside_log_debug("Waiting for more data: %d/%d bytes received",
                        g_cert_recv_total_received, content_length);
            return 0;
        }

        joyinside_log_debug("All data received, processing complete JSON: %d bytes", g_cert_recv_total_received);
        buf = (unsigned char *)g_cert_recv_buffer;
        len = g_cert_recv_total_received;
    } else {
        // content_length == 0 表示一次性接收完整数据
        joyinside_log_info("Received complete data in single chunk: %d bytes", len);
        cleanup_cert_recv_buffer();
    }

    int number;
    int json_len;
    char hex_len_str[16];
    
    char *json_str = calloc(1, HTTP_RECV_BUFFER_SIZE);
    if (json_str == NULL) {
        joyinside_log_err("Failed to allocate memory for JSON string");
        return -1;
    }
    // 解析数据格式: 十六进制长度 + \r\n + JSON数据 + \r\n + 结束标志
    int result = sscanf((const char *)buf, "%15s\r\n%2047[^\r\n]\r\n%d", hex_len_str, json_str, &number);
    if (result != 3) {
        joyinside_log_err("Failed to parse buffer format, expected 3 fields, got %d", result);
        free(json_str);
        cleanup_cert_recv_buffer();
        return -1;
    }
    
    // 将十六进制长度转换为十进制
    json_len = (int)strtol(hex_len_str, NULL, 16);
    joyinside_log_debug("Parsed hex length: %s -> %d bytes, JSON: %.100s...", hex_len_str, json_len, json_str);
    
    // 验证JSON长度
    int actual_json_len = strlen(json_str);
    if (actual_json_len != json_len) {
        joyinside_log_warn("JSON length mismatch: expected %d, actual %d", json_len, actual_json_len);
        // 使用实际长度，但记录警告
        json_len = actual_json_len;
    }

    // 解析JSON数据
    cJSON *root = cJSON_ParseWithLengthOpts(json_str, json_len, NULL, 0);
    if (root == NULL || !cJSON_IsObject(root)) {
        joyinside_log_err("Failed to parse JSON");
        goto exit;
    }

    cJSON *code = cJSON_GetObjectItem(root, "code");
    if (code == NULL || !cJSON_IsString(code)) {
        joyinside_log_err("Failed to get code field");
        goto exit;
    }

    const char *code_value = cJSON_GetStringValue(code);
    if (strcmp(code_value, "SUCCESS") != 0) {
        joyinside_log_err("Response code is not SUCCESS: %s", code_value);
        goto exit;
    }

    cJSON *data = cJSON_GetObjectItem(root, "data");
    if (data == NULL || !cJSON_IsObject(data)) {
        joyinside_log_err("Failed to get data field");
        goto exit;
    }
    
    cJSON *did = cJSON_GetObjectItem(data, "did");
    if (did != NULL && cJSON_IsString(did)) {
        const char *did_value = cJSON_GetStringValue(did);
        if (did_value != NULL) {
            int ret = global_did_set(did_value);
            if (ret != 0) {
                joyinside_log_err("Save did failed, ret = %d", ret);
            }
            joyinside_log_info("Device ID updated: %s", did_value);
        }
    } else {
        joyinside_log_err("Failed to get did field");
        goto exit;
    }
    
    cJSON *device_cert = cJSON_GetObjectItem(data, "deviceCertificate");
    if (device_cert != NULL && cJSON_IsString(device_cert)) {
        const char *cert_value = cJSON_GetStringValue(device_cert);
        if (cert_value != NULL) {
            int ret = global_dev_cert_set(cert_value);
            if (ret != 0) {
                joyinside_log_err("Save device cert failed, ret = %d", ret);
            }
            joyinside_log_info("Device certificate received (length: %d)", strlen(cert_value));
        }
    } else {
        joyinside_log_err("Failed to get deviceCertificate field");
        goto exit;
    }
    
    cJSON *private_key = cJSON_GetObjectItem(data, "privateKey");
    if (private_key != NULL && cJSON_IsString(private_key)) {
        const char *key_value = cJSON_GetStringValue(private_key);
        if (key_value != NULL) {
            int ret = global_private_key_set(key_value);
            if (ret != 0) {
                joyinside_log_err("Save private key failed, ret = %d", ret);
            }
            joyinside_log_info("Private key received (length: %d)", strlen(key_value));
        }
    } else {
        joyinside_log_err("Failed to get privateKey field");
        goto exit;
    }
    
    joyinside_log_info("Certificate retrieval completed successfully");
    cJSON_Delete(root);

    // 清理接收缓冲区内存
    free(json_str);
    cleanup_cert_recv_buffer();
    joyinside_set_event(JOYINSIDE_EVENT_CERT_POST_SUCCEED);
    return 0;

exit:
    if (json_str) free(json_str);
    cJSON_Delete(root);
    cleanup_cert_recv_buffer();
    return -1;
}

#define CERT_POST_BODY(buf, len, cert_token) \
    do { \
        snprintf((buf), (len), "{\"certToken\":\"%s\"}", cert_token); \
    } while(0)
#define CERT_POST_APPID_TEST         "jdsmart-device-iot"
#define CERT_POST_FUNCTIONID_TEST    "V1_xiot_getCert"
#define POST_BODY_BUFFER_SIZE        128
#define POST_BODY_JSON_FORMAT_SIZE   20

#define TIMESTAMP_STRING_LEN_MS 21



int post_cert(const char *server, const char *cert_token)
{
    // 输入参数验证
    if (cert_token == NULL || strlen(cert_token) == 0) {
        joyinside_log_err("cert_token param cannot be NULL or empty");
        return -3;
    }
    
    if (server == NULL || strlen(server) == 0) {
        joyinside_log_err("server param cannot be NULL or empty");
        return -4;
    }

    if (strlen(cert_token) > (POST_BODY_BUFFER_SIZE - POST_BODY_JSON_FORMAT_SIZE)) {
        joyinside_log_err("cert_token is too long: %zu bytes", strlen(cert_token));
        return -5;
    }

    int ret = -1;

    char *sign_buff = NULL;
    char *sign = NULL;
    char *url_str = NULL;

    const char *secret_key = SECRET_KEY;
    const char *appid = CERT_POST_APPID_TEST;
    const char *functionid = CERT_POST_FUNCTIONID_TEST;

    char post_body[POST_BODY_BUFFER_SIZE] = {0};
    CERT_POST_BODY(post_body, sizeof(post_body), cert_token);

    uint64_t timestamp = joyinside_get_timestamp_ms();
    if (timestamp == 0) {
        joyinside_log_err("Failed to get timestamp");
        return -1;
    }
    char timestamp_str[TIMESTAMP_STRING_LEN_MS] = {0x00};
    snprintf(timestamp_str, sizeof(timestamp_str)-1, "%llu", (unsigned long long)timestamp);
    joyinside_log_debug("Using timestamp: %s", timestamp_str);

    sign_buff = calloc(1, SIGNATURE_BUFFER_SIZE);
    if (!sign_buff) {
        joyinside_log_err("Failed to alloc signature buffer");
        goto cleanup;
    }
    snprintf(sign_buff, SIGNATURE_BUFFER_SIZE, "%s&%s&%s", appid, functionid, timestamp_str);
    joyinside_log_debug("sign_buff: %s", sign_buff);

    uint8_t output[32];
    esp_err_t err = hmac_sha256_sign((const unsigned char *)secret_key, strlen(secret_key), (const unsigned char *)sign_buff, strlen(sign_buff), output);
    if (err != ESP_OK) {
        joyinside_log_err("HMAC sign failed, error code: %d", err);
        goto cleanup;
    }
    
    sign = bytes_to_hex(output, sizeof(output));
    if (sign == NULL) {
        joyinside_log_err("Failed to convert bytes to hex");
        goto cleanup;
    }   
    joyinside_log_debug("sign success: %s", sign);

    url_str = calloc(1, URL_SIZE_MAX);
    if (!url_str) {
        joyinside_log_err("Failed to alloc URL buffer");
        goto cleanup;
    } 
    COLOR_API_URL(url_str, URL_SIZE_MAX, server, timestamp_str, sign);
    const char *headers = "Content-Type: application/json;charset=UTF-8\r\n";
    ret = joyinside_http_post(url_str, 0, headers, post_body, strlen(post_body), get_cert_recv_cb, NULL);
    if (ret != 0) {
        joyinside_log_err("Failed to post cert");
    }

cleanup:
    if (sign_buff) free(sign_buff);
    if (url_str) free(url_str);
    if (sign) free(sign);
    return ret ? -1 : 0;
}
