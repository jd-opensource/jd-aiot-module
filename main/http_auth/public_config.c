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
#include "joyinside_log.h"
#include "joyinside_kv.h"

#include "http_auth.h"
#include "joyinside_event.h"
#include "joyinside_time.h"
#include "state.h"


#define FUNCTION_ID                 "V1_xiot_getPublicConfig"

#define SECRET_KEY_LEN              32
#define SECRET_KEY_BINARY_LEN       16  // 32个十六进制字符 = 16字节

#define SIGNATURE_BUFFER_SIZE       1024
#define POST_BODY_BUFFER_SIZE       128


typedef struct
{
    char *buffer;
    int buffer_size;
    int total_received;
} http_recv_data_t;

static http_recv_data_t g_public_config_recv_data;

static void cleanup_http_recv_buffer(void)
{
    if (g_public_config_recv_data.buffer != NULL) {
        free(g_public_config_recv_data.buffer);
        g_public_config_recv_data.buffer = NULL;
        g_public_config_recv_data.buffer_size = 0;
        g_public_config_recv_data.total_received = 0;
    }
}

static int public_config_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    joyinside_log_debug("Recveived data: len=%d, offset=%d, content_length=%d", len, offset, content_length);
    joyinside_log_debug("Recveived chunk: %.*s", len, (char *)buf);

    if (content_length > 0) {
        if (g_public_config_recv_data.buffer == NULL) {
            g_public_config_recv_data.buffer_size = content_length + 1;
            g_public_config_recv_data.buffer = (char *)malloc(g_public_config_recv_data.buffer_size);
            if (g_public_config_recv_data.buffer == NULL) {
                joyinside_log_err("Failed to allocate memory for receive buffer (%d bytes)", g_public_config_recv_data.buffer_size);
                return -1;
            }
            memset(g_public_config_recv_data.buffer, 0, g_public_config_recv_data.buffer_size);
            g_public_config_recv_data.total_received = 0;
            joyinside_log_debug("Allocted receive buffer: %d bytes", g_public_config_recv_data.buffer_size);
        }

        if (g_public_config_recv_data.total_received + len > content_length) {
            joyinside_log_err("buffer overflow: receive=%d, len=%d, content_length=%d", 
                g_public_config_recv_data.total_received, len, content_length);
            cleanup_http_recv_buffer();
            return -1;
        }

        memcpy(g_public_config_recv_data.buffer + g_public_config_recv_data.total_received, buf, len);
        g_public_config_recv_data.total_received += len;

        if (g_public_config_recv_data.total_received < content_length) {
            joyinside_log_debug("Waiting for more data: %d/%d bytes received", 
                g_public_config_recv_data.total_received, content_length);
            return 0;
        }

        joyinside_log_debug("ALL data received, processing complete JSON: %d bytes", g_public_config_recv_data.total_received);
        buf = (unsigned char *)g_public_config_recv_data.buffer;
        len = g_public_config_recv_data.total_received;
    } else {
        joyinside_log_info("Received complete data in signle chunk: %d bytes", len);
        cleanup_http_recv_buffer();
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
        goto exit;
    }
    
    // 将十六进制长度转换为十进制
    json_len = (int)strtol(hex_len_str, NULL, 16);
    joyinside_log_debug("Parsed hex length: %s -> %d bytes, JSON: %.100s...", hex_len_str, json_len, json_str);

    int actual_json_len = strlen(json_str);
    if (actual_json_len != json_len) {
        joyinside_log_warn("JSON length mismatch: expected %d, actual %d", json_len, actual_json_len);
        json_len = actual_json_len;
    }

    cJSON *root = cJSON_ParseWithLengthOpts(json_str, json_len, NULL, 0);
    if (root == NULL || !cJSON_IsObject(root)) {
        joyinside_log_err("Failed to parse JSON");
        goto exit;
    }

    cJSON *code = cJSON_GetObjectItem(root, "code");
    if (code == NULL || !cJSON_IsString(code)) {
        joyinside_log_err("Failed to get code field");
        goto failed;
    }

    cJSON *data = cJSON_GetObjectItem(root, "data");
    if (data == NULL || !cJSON_IsObject(data)) {
        joyinside_log_err("Failed to get data field");
        goto failed;
    }

    cJSON *cert_url = cJSON_GetObjectItem(data, CERT_URL);
    if (cert_url != NULL && cJSON_IsString(cert_url)) {
        const char *cert_url_str = cJSON_GetStringValue(cert_url);
        if (cert_url_str != NULL) {
            // 获取证书
            joyinside_log_info("cert_url: %s", cert_url_str);
            cert_register_url_set(cert_url_str);
        }
    } else {
        goto failed;
    }

    cJSON *accesspoint_url = cJSON_GetObjectItem(data, ACCESSPOINT_URL);
    if (accesspoint_url != NULL && cJSON_IsString(accesspoint_url)) {
        const char *accesspoint_url_str = cJSON_GetStringValue(accesspoint_url);
        if (accesspoint_url_str != NULL) {
            // 获取接入点地址
            joyinside_log_info("accesspoint_url: %s", accesspoint_url_str);
            accesspoint_url_set(accesspoint_url_str);
        }
    } else {
        goto failed;
    }

    cJSON *ai_botid_url = cJSON_GetObjectItem(data, AI_DEVICE_REGISTER_URL);
    if (ai_botid_url != NULL && cJSON_IsString(ai_botid_url)) {
        const char *ai_botid_url_str = cJSON_GetStringValue(ai_botid_url);
        if (ai_botid_url_str != NULL) {
            // 获取AI设备注册地址
            joyinside_log_info("ai_botid_url: %s", ai_botid_url_str);
            botid_register_url_set(ai_botid_url_str);
        }
    } else {
        goto failed;
    }

    cJSON *ai_audio_config = cJSON_GetObjectItem(data, AI_AUDIO_CONNECT_CONFIG);
    if (ai_audio_config != NULL && cJSON_IsString(ai_audio_config)) {
        const char *ai_audio_config_str = cJSON_GetStringValue(ai_audio_config);
        if (ai_audio_config_str != NULL) {
            joyinside_log_info("ai_audio_config: %s", ai_audio_config_str);
            int len = strlen(ai_audio_config_str);
            int ret = joyinside_kv_set(JOYINSIDE_KV_AI_CONFIG_STR, ai_audio_config_str, len);
            if (ret != 0) {
                joyinside_set_event(JOYINSIDE_EVENT_PUBLIC_CONFIG_POST_FAILED);
            }
        }
    } else {
        goto failed;
    }

    joyinside_set_event(JOYINSIDE_EVENT_PUBLIC_CONFIG_POST_SUCCEED);
    cJSON_Delete(root);
    cleanup_http_recv_buffer();
    return 0;

failed:
    cJSON_Delete(root);
exit:
    if (json_str) free(json_str);
    joyinside_set_event(JOYINSIDE_EVENT_PUBLIC_CONFIG_POST_FAILED);
    cleanup_http_recv_buffer();
    return -1;
}

int post_public_config(const char *server, const char *body_str)
{

    if (server == NULL || strlen(server) == 0) {
        joyinside_log_err("server param cannot be NULL or empty");
        return -1;
    }

    if (body_str == NULL || strlen(body_str) == 0) {
        joyinside_log_err("body_str param cannot be NULL or empty");
        return -1;
    }

    int ret = -1;

    char *sign_buff = NULL;
    char *sign = NULL;
    char *url_buff = NULL;

    const char *secret_key = SECRET_KEY;
    const char *appid = APP_ID;
    const char *functionid = FUNCTION_ID;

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
    joyinside_log_debug("sign_buff:%s", sign_buff);

    uint8_t output[HMAC_OUTPUT_SIZE];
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

    url_buff = calloc(1, URL_SIZE_MAX);
    if (!url_buff) {
        joyinside_log_err("Failed to alloc URL buffer");
        goto cleanup;
    } 
    COLOR_API_URL(url_buff, URL_SIZE_MAX, server, timestamp_str, sign);
    
    const char headers[HEADERS_SIZE_MAX] = 
        "Referer: http://www.jd.com\r\n"
        "Content-Type: application/json\r\n";
    
    int body_len = strlen(body_str);
    
    ret = joyinside_http_post(url_buff, 0, headers, body_str, body_len, public_config_recv_cb, NULL);
    if (ret != 0) {
        joyinside_log_err("Failed to post public config");
    }

cleanup:
    if (sign_buff) free(sign_buff);
    if (url_buff) free(url_buff);
    if (sign) free(sign);
    return ret ? -1 : 0;
}


