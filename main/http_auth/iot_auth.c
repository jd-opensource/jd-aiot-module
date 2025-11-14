#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include "cJSON.h"
#include "mbedtls/md.h"

#include "hal_http.h"
#include "dev_info.h"
#include "ws_params.h"
#include "global.h"
#include "http_auth.h"
#include "hal_log.h"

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
        hal_log_info("Receive buffer cleaned up");
    }
}

static int get_cert_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    hal_log_info("Received data: len=%d, offset=%d, content_length=%d", len, offset, content_length);
    hal_log_info("Received chunk: %.*s", len, (char *)buf);

    // 处理分块数据接收
    if (content_length > 0) {
        // 第一次接收数据时初始化缓冲区
        if (g_cert_recv_buffer == NULL) {
            g_cert_recv_buffer_size = content_length + 1; // +1 for null terminator
            g_cert_recv_buffer = (char *)malloc(g_cert_recv_buffer_size);
            if (g_cert_recv_buffer == NULL) {
                hal_log_err("Failed to allocate memory for receive buffer (%d bytes)", g_cert_recv_buffer_size);
                return -1;
            }
            memset(g_cert_recv_buffer, 0, g_cert_recv_buffer_size);
            g_cert_recv_total_received = 0;
            hal_log_info("Allocated receive buffer: %d bytes", g_cert_recv_buffer_size);
        }

        // 检查缓冲区空间是否足够
        if (g_cert_recv_total_received + len > content_length) {
            hal_log_err("Buffer overflow: received=%d, len=%d, content_length=%d",
                       g_cert_recv_total_received, len, content_length);
            cleanup_cert_recv_buffer();
            return -1;
        }

        // 将接收到的数据拷贝到缓冲区
        memcpy(g_cert_recv_buffer + g_cert_recv_total_received, buf, len);
        g_cert_recv_total_received += len;

        hal_log_info("Data copied to buffer: total_received=%d/%d",
                    g_cert_recv_total_received, content_length);

        // 如果还有数据未接收完，继续等待
        if (g_cert_recv_total_received < content_length) {
            hal_log_info("Waiting for more data: %d/%d bytes received",
                        g_cert_recv_total_received, content_length);
            return 0;
        }

        hal_log_info("All data received, processing complete JSON: %d bytes", g_cert_recv_total_received);
        buf = (unsigned char *)g_cert_recv_buffer;
        len = g_cert_recv_total_received;
    } else {
        // content_length == 0 表示一次性接收完整数据
        hal_log_info("Received complete data in single chunk: %d bytes", len);
        cleanup_cert_recv_buffer();
    }

    int number;
    int json_len;
    char json_str[2048];  // 增加缓冲区大小以容纳更长的JSON
    char hex_len_str[16];
    
    // 解析数据格式: 十六进制长度 + \r\n + JSON数据 + \r\n + 结束标志
    int result = sscanf((const char *)buf, "%15s\r\n%2047[^\r\n]\r\n%d", hex_len_str, json_str, &number);
    
    if (result != 3) {
        hal_log_err("Failed to parse buffer format, expected 3 fields, got %d", result);
        cleanup_cert_recv_buffer();
        return -1;
    }
    
    // 将十六进制长度转换为十进制
    json_len = (int)strtol(hex_len_str, NULL, 16);
    hal_log_info("Parsed hex length: %s -> %d bytes, JSON: %.100s...", hex_len_str, json_len, json_str);
    
    // 验证JSON长度
    int actual_json_len = strlen(json_str);
    if (actual_json_len != json_len) {
        hal_log_warn("JSON length mismatch: expected %d, actual %d", json_len, actual_json_len);
        // 使用实际长度，但记录警告
        json_len = actual_json_len;
    }

    // 解析JSON数据
    cJSON *root = cJSON_ParseWithLengthOpts(json_str, json_len, NULL, 0);
    if (root == NULL || !cJSON_IsObject(root)) {
        hal_log_err("Failed to parse JSON");
        cleanup_cert_recv_buffer();
        return -1;
    }

    cJSON *code = cJSON_GetObjectItem(root, "code");
    if (code == NULL || !cJSON_IsString(code)) {
        hal_log_err("Failed to get code field");
        cJSON_Delete(root);
        cleanup_cert_recv_buffer();
        return -1;
    }

    const char *code_value = cJSON_GetStringValue(code);
    if (strcmp(code_value, "SUCCESS") != 0) {
        hal_log_err("Response code is not SUCCESS: %s", code_value);
        cJSON_Delete(root);
        cleanup_cert_recv_buffer();
        return -1;
    }
    
    // if (strcmp(code_value, "SUCCESS") != 0) {
    //     cJSON *message = cJSON_GetObjectItem(root, "message");
    //     if (message != NULL && cJSON_IsString(message)) {
    //         char *message_value = cJSON_GetStringValue(message);
    //         hal_log_err("Response message: %s", message_value);
    //     } else {
    //         hal_log_err("Failed to get message field");
    //     }
    //     return -1;
    // }

    cJSON *data = cJSON_GetObjectItem(root, "data");
    if (data == NULL || !cJSON_IsObject(data)) {
        hal_log_err("Failed to get data field");
        cJSON_Delete(root);
        cleanup_cert_recv_buffer();
        return -1;
    }
    
    cJSON *did = cJSON_GetObjectItem(data, "did");
    if (did != NULL && cJSON_IsString(did)) {
        const char *did_value = cJSON_GetStringValue(did);
        if (did_value != NULL) {
            int ret = global_did_set(did_value);
            if (ret != 0) {
                hal_log_err("Save did failed, ret = %d", ret);
            }
            hal_log_info("Device ID updated: %s", did_value);
        }
    }
    
    cJSON *device_cert = cJSON_GetObjectItem(data, "deviceCertificate");
    if (device_cert != NULL && cJSON_IsString(device_cert)) {
        const char *cert_value = cJSON_GetStringValue(device_cert);
        if (cert_value != NULL) {
            int ret = global_dev_cert_set(cert_value);
            if (ret != 0) {
                hal_log_err("Save device cert failed, ret = %d", ret);
            }
            hal_log_info("Device certificate received (length: %d)", strlen(cert_value));
        }
    } else {
        hal_log_err("Failed to get deviceCertificate field");
        cJSON_Delete(root);
        cleanup_cert_recv_buffer();
        return -1;
    }
    
    cJSON *private_key = cJSON_GetObjectItem(data, "privateKey");
    if (private_key != NULL && cJSON_IsString(private_key)) {
        const char *key_value = cJSON_GetStringValue(private_key);
        if (key_value != NULL) {
            int ret = global_private_key_set(key_value);
            if (ret != 0) {
                hal_log_err("Save private key failed, ret = %d", ret);
            }
            hal_log_info("Private key received (length: %d)", strlen(key_value));
        }
    } else {
        hal_log_err("Failed to get privateKey field");
        cJSON_Delete(root);
        cleanup_cert_recv_buffer();
        return -1;
    }
    
    hal_log_info("Certificate retrieval completed successfully");
    cJSON_Delete(root);

    // 清理接收缓冲区内存
    cleanup_cert_recv_buffer();

    event_manager_post_event(APP_EVENT_CERT_POST_SUCCEED, NULL, 0, portMAX_DELAY);

    return 0;
}

#define CERT_POST_BODY(buf, len, cert_token) \
    do { \
        snprintf((buf), (len), "{\"certToken\":\"%s\"}", cert_token); \
    } while(0)
#define CERT_POST_APPID_TEST         "jdsmart-device-iot"
#define CERT_POST_FUNCTIONID_TEST    "V1_xiot_getCert"
#define POST_BODY_BUFFER_SIZE        128

#define TIMESTAMP_STRING_LEN_MS 21



int post_cert(const char *server, const char *cert_token)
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
    hal_log_info("secret_key: %s", secret_key);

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
    // snprintf(buff, SIGNATURE_BUFFER_SIZE, "%s&%s&%s&%s", appid, post_body, functionid, timestamp_str);
    snprintf(buff, SIGNATURE_BUFFER_SIZE, "%s&%s&%s", appid, functionid, timestamp_str);
    hal_log_err("buff:%s", buff);

    uint8_t output[32];
    esp_err_t err = hmac_sha256_sign((const unsigned char *)secret_key, strlen(secret_key), (const unsigned char *)buff, strlen(buff), output);
    if (err != ESP_OK) {
        hal_log_err("HMAC sign failed, error code: %d", err);
        return -1;
    }
    free(secret_key);
    free(buff);
    
    char *sign = bytes_to_hex(output, sizeof(output));
    if (sign == NULL) {
        hal_log_err("Failed to convert bytes to hex");
        return -2;
    }
    
    hal_log_info("sign success: %s", sign);

    char url[URL_SIZE_MAX];
    COLOR_API_URL(url, URL_SIZE_MAX, server, timestamp_str, sign);
    const char *headers = "Content-Type: application/json;charset=UTF-8\r\n";
    hal_http_post(url, 0, headers, post_body, strlen(post_body), get_cert_recv_cb, NULL);

    free(sign);
    return 0;
}
