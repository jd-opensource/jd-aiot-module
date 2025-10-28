#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include "esp_err.h"
#include "cJSON.h"
#include "mbedtls/md.h"

#include "hal_http.h"
#include "dev_info.h"
#include "hal_log.h"
#include "ws_params.h"
#include "global.h"
#include "iot_auth.h"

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

// HTTP chunked编码数据清理函数
static char* clean_chunked_data(const char* raw_data, int raw_len, int* clean_len)
{
    if (raw_data == NULL || raw_len <= 0 || clean_len == NULL) {
        hal_log_err("Invalid parameters for chunked data cleaning");
        return NULL;
    }

    // 分配清理后的数据缓冲区（最大不会超过原始数据长度）
    char* clean_data = (char*)malloc(raw_len + 1);
    if (clean_data == NULL) {
        hal_log_err("Failed to allocate memory for clean data buffer");
        return NULL;
    }

    int clean_pos = 0;
    int pos = 0;
    bool in_json = false;
    
    hal_log_info("Starting chunked data cleaning, raw_len=%d", raw_len);
    
    while (pos < raw_len) {
        // 跳过行首的空白字符
        while (pos < raw_len && (raw_data[pos] == '\r' || raw_data[pos] == '\n' || raw_data[pos] == ' ')) {
            pos++;
        }
        
        if (pos >= raw_len) break;
        
        // 检查是否是JSON数据的开始
        if (raw_data[pos] == '{') {
            in_json = true;
            hal_log_info("Found JSON start at position %d", pos);
        }
        
        // 如果还没有进入JSON数据，检查是否是十六进制长度标识符
        if (!in_json) {
            // 查找这一行的结束位置
            int line_end = pos;
            while (line_end < raw_len && raw_data[line_end] != '\r' && raw_data[line_end] != '\n') {
                line_end++;
            }
            
            // 检查这一行是否只包含十六进制数字（chunked长度标识符）
            bool is_hex_length = true;
            if (line_end > pos) {
                for (int i = pos; i < line_end; i++) {
                    if (!isxdigit(raw_data[i])) {
                        is_hex_length = false;
                        break;
                    }
                }
                
                if (is_hex_length) {
                    // 这是一个长度标识符行，跳过它
                    char hex_str[32] = {0};
                    int hex_len = (line_end - pos) < 31 ? (line_end - pos) : 31;
                    strncpy(hex_str, raw_data + pos, hex_len);
                    hal_log_info("Skipping hex length identifier: %s", hex_str);
                    pos = line_end;
                    continue;
                }
            }
        }
        
        // 复制当前字符到清理后的缓冲区
        if (in_json || raw_data[pos] == '{') {
            clean_data[clean_pos++] = raw_data[pos];
            
            // 检查JSON数据是否结束
            if (raw_data[pos] == '}') {
                // 简单的括号匹配检查，这里假设JSON是完整的
                // 在实际应用中可能需要更复杂的JSON结构检查
                int brace_count = 0;
                for (int i = 0; i < clean_pos; i++) {
                    if (clean_data[i] == '{') brace_count++;
                    else if (clean_data[i] == '}') brace_count--;
                }
                
                if (brace_count == 0) {
                    hal_log_info("JSON data extraction completed at position %d", pos);
                    break;
                }
            }
        }
        
        pos++;
    }
    
    // 添加字符串结束符
    clean_data[clean_pos] = '\0';
    *clean_len = clean_pos;
    
    hal_log_info("Chunked data cleaning completed: original=%d bytes, cleaned=%d bytes", raw_len, clean_pos);
    
    if (clean_pos > 0) {
        hal_log_info("Cleaned JSON preview: %.100s%s", clean_data, clean_pos > 100 ? "..." : "");
    }
    
    return clean_data;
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

    // 解析JSON数据
    cJSON *root = cJSON_ParseWithLengthOpts((const char *)final_buf, final_len, NULL, 0);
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
        cleanup_cert_recv_buffer();
        return -1;
    }
    
    cJSON *private_key = cJSON_GetObjectItem(data, "privateKey");
    if (private_key != NULL && cJSON_IsString(private_key)) {
        const char *key_value = cJSON_GetStringValue(private_key);
        if (key_value != NULL) {
            set_private_key(key_value);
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

    if ((global_botid_get() == NULL) && (global_did_get() != NULL)) {
        // evloop_run(get_global_evloop(), post_botid_inloop, NULL, NULL);
        post_access_token();
    }

    return 0;
}

#define CERT_POST_BODY(buf, len, cert_token) \
    do { \
        snprintf((buf), (len), "{\"certToken\":\"%s\"}", cert_token); \
    } while(0)
#define CERT_POST_APPID_TEST         "jdsmart-device-iot"
#define CERT_POST_FUNCTIONID_TEST    "V1_xiot_getCert"
#define SIGNATURE_BUFFER_SIZE        1024
#define POST_BODY_BUFFER_SIZE        128

#define TIMESTAMP_STRING_LEN_MS 21

esp_err_t hmac_md5_sign(const unsigned char *key, size_t key_len, const unsigned char *data, size_t data_len, uint8_t *output)
{
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    const mbedtls_md_info_t *md_info = mbedtls_md_info_from_type(MBEDTLS_MD_MD5);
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

int post_cert(const char *cert_token)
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

    char *url = calloc(1, 1024);
    snprintf(url, 1024, GET_CERT_TOKEN_TEST_URL, timestamp_str, sign);
    const char *headers = "Content-Type: application/json;charset=UTF-8\r\n";
    hal_http_post(url, 0, headers, post_body, strlen(post_body), get_cert_recv_cb, NULL);

    free(sign);
    return 0;
}

// #define POST_BOTID_TOKEN_TEST_URL      "https://joy-inside-api.jd.com/op/bot/register"
#define POST_BOTID_TOKEN_TEST_URL       "https://pre-joyinside-api.jd.com/op/bot/register"
#define POST_ACCESSTOKEN_CONTENT_TYPE   "Content-Type:application/json"

#define POST_ACCESSTOKEN_TEST_URL       "http://pre-joyinside.jd.com/auth/getToken"
#define POST_BOTID_TOKEN_NEW_TEST_URL   "http://pre-joyinside.jd.com/device/register"

#define POST_ACCESSTOKEN_URL            "https://joyinside.jd.com/auth/getToken"
#define POST_BOTID_TOKEN_NEW_URL        "https://joyinside.jd.com/device/register"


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

#define TIMESTAMP_STRING_LEN_SEC 11

#define TEST_ENV            1

#include "ws_params.h"
#define NONCE_LEN 16


#define DEVICE_REGISTER_POST_HEADER(buf, access_token) \
    snprintf(buf, sizeof(buf), "Authorization: Bearer %s\r\nContent-Type: application/json; charset=utf-8", access_token)

static int post_device_register_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    hal_log_warn("%s", (char *)buf);
    cJSON *root = cJSON_ParseWithLengthOpts((const char *)buf, len, NULL, 0);
    if (root == NULL || !cJSON_IsObject(root)) {
        hal_log_err("Failed to parse JSON");
        return -1;
    }
    cJSON *state = cJSON_GetObjectItem(root, "state");
    if (state == NULL || !cJSON_IsString(state)) {
        hal_log_err("Failed to get code field");
        cJSON_Delete(root);
        return -1;
    }

    const char *state_value = cJSON_GetStringValue(state);
    if (strcmp(state_value, "SUCCESS") != 0) {
        hal_log_err("Response code is not SUCCESS: %s", state_value);
        cJSON_Delete(root);
        return -1;
    }

    cJSON *data = cJSON_GetObjectItem(root, "data");
    if (data != NULL || !cJSON_IsString(data)) {
        const char *botid = cJSON_GetStringValue(data);
        if (botid != NULL) {
            int ret = global_botid_set(botid);
            if (ret != 0) {
                hal_log_err("save botid Failed; ret = %d", ret);
            }
            hal_log_info("Bot ID received: %s", botid);
        }
    } else {
        hal_log_err("Failed to get botid field");
        cJSON_Delete(root);
        return -1;
    }
    
    hal_log_info("botid retrieval completed successfully");
    cJSON_Delete(root);

    connect_cloud();

    return 0;
}

static int post_device_register(char *access_token)
{
    cJSON *json = cJSON_CreateObject();
    cJSON_AddNumberToObject(json, "appId", TEST_ENV ? 10108 : 10068);
    cJSON_AddStringToObject(json, "deviceId", TEST_ENV ? "00@10wBV" : global_did_get());
    cJSON_AddStringToObject(json, "type", DEVICE_TYPE);
    cJSON_AddStringToObject(json, "vendorId", TEST_ENV ? TEST_VENDOR_ID : VENDOR_ID);
    cJSON_AddStringToObject(json, "name", TEST_ENV ? "00@10wBV" : global_did_get());

    char *post_body = cJSON_Print(json);
    if (post_body == NULL) {
        hal_log_err("Failed to create JSON post body");
        cJSON_Delete(json);
        return -1;
    }
    hal_log_info("Post body: %s", post_body);
    
    char post_header[256] = {0x00};
    int len = DEVICE_REGISTER_POST_HEADER(post_header, access_token);
    if (len >= sizeof(post_header)) {
        hal_log_err("post_header buf size(%d) is too small for header(%d)", sizeof(post_header), len);
        return -1;
    }
    hal_log_info("Post Header: %s", post_header);
    
    char *url = calloc(1, 1024);
    if (TEST_ENV) {
        snprintf(url, 1024, "%s", POST_BOTID_TOKEN_NEW_TEST_URL);
    } else {
        snprintf(url, 1024, "%s", POST_BOTID_TOKEN_NEW_URL);
    }
    hal_log_info("Posting to URL: %s", url);
    hal_http_post(url, 0, post_header, post_body, strlen(post_body), post_device_register_recv_cb, NULL);
    return 0;
}



static int post_access_token_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    hal_log_warn("%s", (char *)buf);

    char *access_token_str = NULL;

    cJSON *root = cJSON_ParseWithLengthOpts((const char *)buf, len, NULL, 0);
    if (root == NULL || !cJSON_IsObject(root)) {
        hal_log_err("Failed to parse JSON");
        cJSON_Delete(root);
        return -1;
    }
    cJSON *access_token = cJSON_GetObjectItem(root, "accessToken");
    if (access_token == NULL || !cJSON_IsString(access_token)) {
        hal_log_err("Failed to get accessToken field");
        cJSON_Delete(root);
        return -1;
    } else {
        access_token_str = cJSON_GetStringValue(access_token);
    }
    cJSON *expireln = cJSON_GetObjectItem(root, "expireIn");
    if (expireln == NULL || !cJSON_IsNumber(expireln)) {
        hal_log_err("Failed to get expireln field");
        cJSON_Delete(root);
        return -1;
    }
    cJSON *refreshExpireIn = cJSON_GetObjectItem(root, "refreshExpireIn");
    if (refreshExpireIn == NULL || !cJSON_IsNumber(refreshExpireIn)) {
        hal_log_err("Failed to get refreshExpireIn field");
        cJSON_Delete(root);
        return -1;
    }
    cJSON *code = cJSON_GetObjectItem(root, "code");
    if (code == NULL || !cJSON_IsNumber(code)) {
        hal_log_err("Failed to get code field");
        cJSON_Delete(root);
        return -1;
    }
    // cJSON *msg = cJSON_GetObjectItem(root, "msg");
    // if (msg == NULL || !cJSON_IsString(msg)) {
    //     hal_log_err("Failed to get msg field");
    //     cJSON_Delete(root);
    //     return -1;
    // }
 
    hal_log_info("accessToken retrieval completed successfully");
    post_device_register(access_token_str);

    cJSON_Delete(root);
    return 0;
}

int post_access_token(void)
{
    char *secret_key = NULL;
    char *sign = NULL;

    uint64_t timestamp = get_timestamp_ms();
    hal_log_warn("timestamp: %u", timestamp);
    char timestamp_str[TIMESTAMP_STRING_LEN_MS] = {0x00};
    snprintf(timestamp_str, sizeof(timestamp_str), "%llu", timestamp);
    hal_log_info("Using timestamp: %s", timestamp_str);

    char nonce[NONCE_LEN + 1] = {0x00};
    if (random_string(nonce, sizeof(nonce) - 1) != 0) {
        hal_log_err("Failed to generate nonce");
        return -1;
    }
    hal_log_info("Generated nonce successfully: %s", nonce);

    char *buff = calloc(1, SIGNATURE_BUFFER_SIZE);
    if (TEST_ENV) {
        secret_key = strdup(TEST_BOTID_SECRET_KEY);
        snprintf(buff, SIGNATURE_BUFFER_SIZE, "accesskeyid=%s&accessnonce=%s&accesstimestamp=%s&accessversion=%s", TEST_ACCESS_KEY, nonce, timestamp_str, "V2");
    } else {
        secret_key = strdup(BOTID_SECRET_KEY);
        snprintf(buff, SIGNATURE_BUFFER_SIZE, "accesskeyid=%s&accessnonce=%s&accesstimestamp=%s&accessversion=%s", ACCESS_KEY, nonce, timestamp_str, "V2");
    }
    hal_log_err("buff:%s", buff);

    uint8_t output[16];
    esp_err_t err = hmac_md5_sign((const unsigned char *)secret_key, strlen(secret_key), (const unsigned char *)buff, strlen(buff), output);
    if (err != ESP_OK) {
        hal_log_err("HMAC sign failed, error code:%d", err);
        goto exit;
    }
    hal_log_hex_info(output, sizeof(output));
    sign = bytes_to_hex(output, sizeof(output));
    if (sign == NULL) {
        hal_log_err("failed to covert bytes to hex");
        goto exit;
    }
    hal_log_info("sign success: %s", sign);

    cJSON *json = cJSON_CreateObject();
    cJSON_AddStringToObject(json, "accessVersion", "V2");
    cJSON_AddStringToObject(json, "accessTimestamp", timestamp_str);
    cJSON_AddStringToObject(json, "accessNonce", nonce);
    cJSON_AddStringToObject(json, "accessKeyId", TEST_ENV ? TEST_ACCESS_KEY : ACCESS_KEY);
    cJSON_AddStringToObject(json, "accessSign", sign);
    cJSON_AddStringToObject(json, "vendorId", TEST_ENV ? TEST_VENDOR_ID : VENDOR_ID);

    char *post_body = cJSON_Print(json);
    if (post_body == NULL) {
        hal_log_err("Failed to create JSON post body");
        cJSON_Delete(json);
        goto exit;
    }
    hal_log_info("Post body: %s", post_body);
    char *url = calloc(1, 1024);
    snprintf(url, 1024, "%s", POST_ACCESSTOKEN_TEST_URL);

    hal_log_info("Posting to URL: %s", url);
    hal_http_post(url, 0, POST_ACCESSTOKEN_CONTENT_TYPE, post_body, strlen(post_body), post_access_token_recv_cb, NULL);

    cJSON_Delete(json);
    free(post_body);
    free(url);

exit:
    if (secret_key) {
        free(secret_key);
    }
    if (sign) {
        free(sign);
    }
    if (buff) {
        free(buff);
        buff = NULL;
    }
    return 0;
}
