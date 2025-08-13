#include <esp_random.h>
#include <esp_timer.h>
#include <esp_system.h>
#include <esp_log.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <inttypes.h>
#include "ws_params.h"
#include "hmac_signature.h"

#include "time.h"
#include "sys/time.h"

static const char *TAG = "ws_params";

#define LOG_DEBUG(fmt, ...) ESP_LOGD(TAG, fmt, ##__VA_ARGS__)
#define LOG_INFO(fmt, ...) ESP_LOGI(TAG, fmt, ##__VA_ARGS__)
#define LOG_ERROR(fmt, ...) ESP_LOGE(TAG, fmt, ##__VA_ARGS__)

// 生成 UUID
int uuid_generate(char uuid[37])
{
    LOG_DEBUG("Starting UUID generation");
    
    // 使用esp_timer获取高精度时间戳
    int64_t timestamp = get_timestamp_ms();
    
    // 使用时间戳的低32位作为time_low
    uint32_t time_low = (uint32_t)(timestamp & 0xFFFFFFFF);
    
    // 使用时间戳的高16位作为time_mid
    uint16_t time_mid = (uint16_t)((timestamp >> 32) & 0xFFFF);
    
    // 设置version 4 (随机生成)并使用esp_random()作为time_hi
    uint16_t time_hi_and_version = (uint16_t)(esp_random() & 0x0FFF) | 0x4000;
    
    // 设置变体位(RFC 4122)并使用esp_random()
    uint8_t clock_seq_hi_and_reserved = (uint8_t)((esp_random() & 0x3F) | 0x80);
    uint8_t clock_seq_low = (uint8_t)(esp_random() & 0xFF);
    
    // 生成随机node值
    uint8_t node[6];
    uint32_t random_value = esp_random();
    for (int i = 0; i < 6; i++) {
        if (i % 4 == 0) {
            random_value = esp_random();
        }
        node[i] = (uint8_t)(random_value >> ((i % 4) * 8));
    }
    LOG_DEBUG("UUID generated successfully");

    snprintf(uuid, UUID_STRING_LEN+1, "%08" PRIx32 "-%04" PRIx16 "-%04" PRIx16 "-%02x%02x-%02x%02x%02x%02x%02x%02x",
        time_low,
        time_mid,
        time_hi_and_version,
        clock_seq_hi_and_reserved,
        clock_seq_low,
        node[0], node[1], node[2],
        node[3], node[4], node[5]);
    
    uuid[UUID_STRING_LEN] = '\0';

    return 0;
}

int random_number(int min, int max)
{
    uint32_t random_value = esp_random();
    return min + (random_value % (max - min + 1));
}

// 随机生成字符串函数
int random_string(char *str, int length) 
{
    if (!str || length <= 0) {
        return -1;
    }
    const char charset[] = "123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    int charset_size = sizeof(charset) - 1;
    
    for (int i = 0; i < length; i++) {
        int index = random_number(0, charset_size - 1);
        str[i] = charset[index];
    }
    
    str[length] = '\0';
    return 0;
}

uint64_t get_timestamp_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    uint64_t timestamp = (uint64_t)tv.tv_sec * 1000 + (uint64_t)tv.tv_usec / 1000;
    LOG_DEBUG("Current timestamp: %llu ms", (unsigned long long)timestamp);
    return timestamp;
}

uint64_t get_timestamp_sec(void)
{
    int64_t time_ms = get_timestamp_ms();
    return (uint64_t)(time_ms / 1000);
}

char* ws_generate_auth_params(const ws_auth_config *auth)
{
    LOG_INFO("Starting authentication parameters generation");
    LOG_DEBUG("Auth config - Version: %s, KeyID: %s, KeySecret:%s, BotID: %s",
              auth ? auth->version : "NULL",
              auth ? auth->accessKeySecret: "NULL",
              auth ? auth->accessKeyID : "NULL",
              auth ? auth->botid : "NULL");
    if (!auth || !auth->version || !auth->accessKeyID || !auth->accessKeySecret || !auth->botid) {
        LOG_ERROR("Invalid authentication configuration");
        return NULL;
    }

    if (!auth->version || strcasecmp(auth->version, "V2") != 0) {
        LOG_ERROR("Unsupported auth version: %s (only V2 is supported)",
                  auth->version ? auth->version : "NULL");
        return NULL;
    }

    //Version V2 params 
    char *params = NULL;
    #define NONCE_LEN 16
    char nonce[NONCE_LEN+1] = {0x00};
    if (random_string(nonce, sizeof(nonce)-1) != 0) {
        LOG_ERROR("Failed to generate nonce");
        goto ws_generate_auth_params_finish;
    }
    LOG_DEBUG("Generated nonce successfully: %s", nonce);

    uint64_t timestamp = get_timestamp_ms();
    #define TIMESTAMP_STRING_LEN 21
    char timestamp_str[TIMESTAMP_STRING_LEN] = {0x00};
    snprintf(timestamp_str, sizeof(timestamp_str)-1, "%llu", (unsigned long long)timestamp);
    LOG_DEBUG("Using timestamp: %s", timestamp_str);

    char signature[33] = {0}; // 32 chars for hex string + null terminator
    if (hmac_signature((char *)auth->accessKeyID, (char *)auth->accessKeySecret, nonce, timestamp_str, (char *)auth->botid, signature) != 0) {
        LOG_ERROR("HMAC signature generation failed - KeyID: %s, Nonce: %s, Timestamp: %s",
                  auth->accessKeyID, nonce, timestamp_str);
        goto ws_generate_auth_params_finish;
    }
    LOG_DEBUG("Generated HMAC signature successfully: %s", signature);

    char request_id[UUID_STRING_LEN+1] = {0x00};
    if (uuid_generate(request_id) != 0) {
        LOG_ERROR("Failed to generate request ID");
        goto ws_generate_auth_params_finish;
    }
    LOG_DEBUG("Generated request ID: %s", request_id);
    char session_id[UUID_STRING_LEN+TIMESTAMP_STRING_LEN+2] = {0x00};
    int session_id_len = strlen(request_id) + strlen(timestamp_str) + 2;
    snprintf(session_id, session_id_len, "%s-%s", request_id, timestamp_str);
    session_id[session_id_len-1] = '\0';

    // 计算URL参数字符串的总长度
    size_t params_len = strlen("?botId=") + strlen(auth->botid) +
                       strlen("&sessionId=") + strlen(session_id) +
                       strlen("&requestId=") + strlen(request_id) +
                       strlen("&accessKeyId=") + strlen(auth->accessKeyID) +
                       strlen("&accessTimestamp=") + strlen(timestamp_str) +
                       strlen("&accessNonce=") + strlen(nonce) +
                       strlen("&accessVersion=") + strlen(auth->version) +
                       strlen("&accessSign=") + strlen((char *)signature) + 1 + 
                       strlen("&splitAudioChunkMs=125") + 1;

    params = (char*)malloc(params_len);
    if (!params) {
        LOG_ERROR("Failed to allocate memory for auth parameters");
        goto ws_generate_auth_params_finish;
    }

    // 构造URL参数字符串
    snprintf(params, params_len,
             "?botId=%s&sessionId=%s&requestId=%s&accessKeyId=%s"
             "&accessTimestamp=%s&accessNonce=%s&accessVersion=%s&accessSign=%s&splitAudioChunkMs=125",
             auth->botid, session_id, request_id, auth->accessKeyID,
             timestamp_str, nonce, auth->version, signature);

ws_generate_auth_params_finish:
    LOG_DEBUG("Cleaning up temporary resources");

    if (params) {
        LOG_INFO("Authentication parameters generated successfully");
    } else {
        LOG_ERROR("Failed to generate authentication parameters");
    }
    return params;
}