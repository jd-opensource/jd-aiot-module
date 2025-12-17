#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include "cJSON.h"
#include "mbedtls/md.h"
#include "mbedtls/base64.h"
#include <stdint.h>

#include "joyinside_http.h"
#include "joyinside_log.h"
#include "joyinside_time.h"
#include "http_auth.h"
#include "dev_info.h"
#include "joyinside_event.h"
#include "state.h"

#define BOTID_REGISTER_PAYLOAD_SIZE     64
#define BOTID_REGISTER_BASE64_MAX_SIZE  128

#define BOTID_REGISTER_BUFFER_SIZE      256
#define SIGNATURE_MAX_SIZE              32
#define SIGNATURE_BASE64_MAX_SIZE       128

#define BOTID_REGISTER_RECV_BUFFER_SIZE 1024


#define BOTID_REGISTER_JWT_HEADER   "{\"typ\":\"JWT\",\"alg\":\"HS256\"}"
#define BOTID_REGISTER_JWT_PAYLOAD(buf, len, did, timestamp) \
    snprintf(buf, len, "{\"did\":\"%s\",\"timestamp\": %llu}", did, timestamp);
#define BOTID_REGISTER_HEADER(buf, len, jwt) \
    snprintf(buf, len, "xiot-authorization: Bearer %s\r\nContent-Type: application/json\r\n", jwt);

#define FUNCTION_ID                     "xiot_ai_device_register"

// Base64Url编码表（与标准base64不同，使用'-'和'_'替代'+'和'/'）
static const char base64url_table[] = {
    'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L', 'M',
    'N', 'O', 'P', 'Q', 'R', 'S', 'T', 'U', 'V', 'W', 'X', 'Y', 'Z',
    'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 'm',
    'n', 'o', 'p', 'q', 'r', 's', 't', 'u', 'v', 'w', 'x', 'y', 'z',
    '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', '-', '_'
};

/**
 * Base64Url编码函数
 * @param input 输入数据（二进制数据）
 * @param input_len 输入数据长度
 * @param output_len 输出：编码后字符串长度（不包括终止符）
 * @return 编码后的字符串（需要调用者free），失败返回NULL
 */
char* base64url_encode(const unsigned char* input, size_t input_len, size_t* output_len) {
    if (input == NULL || output_len == NULL) {
        return NULL;
    }
    
    // 计算输出缓冲区大小（每3个字节编码为4个字符）
    size_t output_size = ((input_len + 2) / 3) * 4 + 1; // +1 for null terminator
    
    char* output = (char*)malloc(output_size);
    if (output == NULL) {
        return NULL;
    }
    
    size_t i = 0, j = 0;
    
    // 处理完整的3字节组
    for (; i + 2 < input_len; i += 3) {
        unsigned char byte1 = input[i];
        unsigned char byte2 = input[i + 1];
        unsigned char byte3 = input[i + 2];
        
        // 将3个字节（24位）分成4个6位组
        output[j++] = base64url_table[byte1 >> 2];
        output[j++] = base64url_table[((byte1 & 0x03) << 4) | (byte2 >> 4)];
        output[j++] = base64url_table[((byte2 & 0x0F) << 2) | (byte3 >> 6)];
        output[j++] = base64url_table[byte3 & 0x3F];
    }
    
    // 处理剩余字节
    if (i < input_len) {
        unsigned char byte1 = input[i];
        
        if (i + 1 == input_len) {
            // 剩余1个字节
            output[j++] = base64url_table[byte1 >> 2];
            output[j++] = base64url_table[(byte1 & 0x03) << 4];
            // 注意：base64url通常省略填充字符'='
        } else {
            // 剩余2个字节
            unsigned char byte2 = input[i + 1];
            
            output[j++] = base64url_table[byte1 >> 2];
            output[j++] = base64url_table[((byte1 & 0x03) << 4) | (byte2 >> 4)];
            output[j++] = base64url_table[(byte2 & 0x0F) << 2];
            // 注意：base64url通常省略填充字符'='
        }
    }
    
    output[j] = '\0'; // 添加字符串终止符
    *output_len = j;
    
    return output;
}

int jwt_calculation(const char *did, const char *device_token, char *jwt_data)
{
    if (did == NULL || device_token == NULL) {
        joyinside_log_err("did or device_token is null");
        return -1;
    }

    uint64_t timestamp_s = joyinside_get_timestamp_sec();

    const char *jwt_header = BOTID_REGISTER_JWT_HEADER;

    size_t olen;
    char *header_base64 = base64url_encode((const unsigned char *)jwt_header, strlen(jwt_header), &olen);
    if (header_base64 == NULL) {
        joyinside_log_err("base64url_encode failed; data:%s", jwt_header);
    }

    char jwt_payload[BOTID_REGISTER_PAYLOAD_SIZE] = {0x00};
    int ret = BOTID_REGISTER_JWT_PAYLOAD(jwt_payload, BOTID_REGISTER_PAYLOAD_SIZE, did, timestamp_s);
    joyinside_log_debug("botid_register payload: %s", jwt_payload);
    if (ret >= BOTID_REGISTER_PAYLOAD_SIZE) {
        joyinside_log_err("buf(%d) is too small JWT PATLOAD(%d)", BOTID_REGISTER_PAYLOAD_SIZE, ret);
        return -1;
    }

    char *payload_base64 = base64url_encode((const unsigned char *)jwt_payload, strlen(jwt_payload), &olen);
    if (payload_base64 == NULL) {
        joyinside_log_err("base64url_encode failed; data:%s", jwt_payload);
    }

    char buff[BOTID_REGISTER_BUFFER_SIZE];
    ret = snprintf(buff, BOTID_REGISTER_BUFFER_SIZE, "%s.%s", header_base64, payload_base64);

    uint8_t output[SIGNATURE_MAX_SIZE];
    esp_err_t err = hmac_sha256_sign((const unsigned char *)device_token, strlen(device_token), (uint8_t *)buff, strlen(buff), output);
    if (err != ESP_OK) {
        joyinside_log_err("hmac_sha256_sign failed");
        goto exit;
    }

    char *signature_base64 = base64url_encode((const unsigned char *)output, sizeof(output), &olen);
    if (signature_base64 == NULL) {
        joyinside_log_err("base64url_encode failed; signature_base64");
    }
    joyinside_log_debug("signature_base64:%s", signature_base64);


    int len = strlen(buff);
    ret = snprintf(buff + len, BOTID_REGISTER_BUFFER_SIZE - len, ".%s", signature_base64);
    joyinside_log_debug("botid_register jwt: %s", buff);
    strcpy(jwt_data, buff);

    if (signature_base64) {
        free(signature_base64);
    }

exit:
    if (header_base64) {
        free(header_base64);
    }
    if (payload_base64) {
        free(payload_base64);
    }
    return 0;
}

static int botid_register_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    joyinside_log_debug("Recveived chunk: %.*s", len, (char *)buf);
    char recv_buffer[BOTID_REGISTER_RECV_BUFFER_SIZE] = {0x00};
    memcpy(recv_buffer, buf, len);

    int number;
    int json_len;
    char hex_len_str[16];
    
    char *json_str = calloc(1, HTTP_RECV_BUFFER_SIZE);
    if (json_str == NULL) {
        joyinside_log_err("Failed to allocate memory for json_str");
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
    joyinside_log_info("Parsed hex length: %s -> %d bytes, JSON: %.100s...", hex_len_str, json_len, json_str);

    int actual_json_len = strlen(json_str);
    if (actual_json_len != json_len) {
        joyinside_log_warn("JSON length mismatch: expected %d, actual %d", json_len, actual_json_len);
        json_len = actual_json_len;
    }

    cJSON *root = cJSON_ParseWithLengthOpts(json_str, json_len, NULL, 0);
    if (root == NULL || !cJSON_IsObject(root)) {
        goto exit;
    }

    cJSON *code = cJSON_GetObjectItem(root, "code");
    if (code == NULL || !cJSON_IsString(code)) {
        joyinside_log_err("Failed to get code field");
        goto failed;
    }
    if (strcmp(cJSON_GetStringValue(code), "SUCCESS") != 0) {
        goto failed;
    }

    cJSON *data = cJSON_GetObjectItem(root, "data");
    if (data == NULL || !cJSON_IsObject(data)) {
        joyinside_log_err("Failed to get data field");
        goto failed;
    }

    cJSON *botid = cJSON_GetObjectItem(data, "botId");
    if (botid == NULL || !cJSON_IsString(botid)) {
        joyinside_log_err("Failed to get botId field");
        goto failed;
    }

    char *botid_str = cJSON_GetStringValue(botid);
    if (botid_str != NULL) {
        global_botid_set(botid_str);
    }

    free(json_str);
    joyinside_set_event(JOYINSIDE_EVENT_BOTID_POST_SUCCEED);
    cJSON_Delete(root);
    return 0;
failed:
    cJSON_Delete(root);
exit:
    free(json_str);
    joyinside_set_event(JOYINSIDE_EVENT_BOTID_POST_FAILED);
    return -1;
}

int botid_register(const char *server)
{
    char *did = global_did_get();
    if (did == NULL) {
        joyinside_log_err("Failed to get device ID");
        return -1;
    }
    char *device_token = global_device_token_get();
    if (device_token == NULL) {
        joyinside_log_err("Failed to get device token");
        // 重新获取accesskey
        return -1;
    }
    char jwt_data[BOTID_REGISTER_BUFFER_SIZE];
    int ret = jwt_calculation(did, device_token, jwt_data);
    if (ret != 0) {
        return -1;
    }

    char *sign_buff = NULL;
    char *sign = NULL;
    char *url_str = NULL;

    const char *secret_key = SECRET_KEY;
    const char *appid = APP_ID;
    const char *functionid = FUNCTION_ID;

    uint64_t timestamp_ms = joyinside_get_timestamp_ms();
    char timestamp_str[TIMESTAMP_STRING_LEN_MS];
    snprintf(timestamp_str, sizeof(timestamp_str)-1, "%llu", (unsigned long long)timestamp_ms);
    joyinside_log_debug("Using timestamp: %s", timestamp_str);

    sign_buff = calloc(1, SIGNATURE_BUFFER_SIZE);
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

    char headers[BOTID_REGISTER_BUFFER_SIZE];
    BOTID_REGISTER_HEADER(headers, BOTID_REGISTER_BUFFER_SIZE, jwt_data);
    joyinside_log_debug("botid_register headers: %s", headers);

    url_str = calloc(1, URL_SIZE_MAX);
    COLOR_API_URL(url_str, URL_SIZE_MAX, server, timestamp_str, sign);

    ret = joyinside_http_post(url_str, 0, headers, NULL, 0, botid_register_recv_cb, NULL);
    if (ret != 0) {
        joyinside_log_err("Failed to register botid");
    }

cleanup:
    if (sign_buff) free(sign_buff);
    if (url_str) free(url_str);
    if (sign) free(sign);
    return ret ? -1 : 0;
}

