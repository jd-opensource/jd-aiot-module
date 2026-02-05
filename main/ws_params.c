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

#include "hal_log.h"
#include "hal_time.h"

char* ws_generate_auth_params(const ws_auth_config *auth, char access_sign[33])
{
    hal_log_info("Starting authentication parameters generation");
    hal_log_debug("Auth config - Version: %s, KeyID: %s, KeySecret:%s, BotID: %s",
              auth ? auth->version : "NULL",
              auth ? auth->accessKeySecret: "NULL",
              auth ? auth->accessKeyID : "NULL",
              auth ? auth->botid : "NULL");
    if (!auth || !auth->version || !auth->accessKeyID || !auth->accessKeySecret || !auth->botid) {
        hal_log_err("Invalid authentication configuration");
        return NULL;
    }

    if (!auth->version || strcasecmp(auth->version, "V2") != 0) {
        hal_log_err("Unsupported auth version: %s (only V2 is supported)",
                  auth->version ? auth->version : "NULL");
        return NULL;
    }

    //Version V2 params 
    char *params = NULL;
    #define NONCE_LEN 16
    char nonce[NONCE_LEN+1] = {0x00};
    if (hal_random_string(nonce, sizeof(nonce)-1) != 0) {
        hal_log_err("Failed to generate nonce");
        goto ws_generate_auth_params_finish;
    }
    hal_log_debug("Generated nonce successfully: %s", nonce);

    #define TIMESTAMP_STRING_LEN 32
    char timestamp_str[TIMESTAMP_STRING_LEN] = {0x00};
    hal_timestamp_ms_str(timestamp_str);
    hal_log_debug("Using timestamp: %s", timestamp_str);

    char signature[33] = {0}; // 32 chars for hex string + null terminator
    if (hmac_signature((char *)auth->accessKeyID, (char *)auth->accessKeySecret, nonce, timestamp_str, (char *)auth->botid, signature) != 0) {
        hal_log_err("HMAC signature generation failed - KeyID: %s, Nonce: %s, Timestamp: %s",
                  auth->accessKeyID, nonce, timestamp_str);
        goto ws_generate_auth_params_finish;
    }
    hal_log_debug("Generated HMAC signature successfully: %s", signature);
    strncpy(access_sign, signature, strlen(signature));

    char request_id[UUID_STRING_LEN+1] = {0x00};
    if (uuid_generate(request_id) != 0) {
        hal_log_err("Failed to generate request ID");
        goto ws_generate_auth_params_finish;
    }
    hal_log_debug("Generated request ID: %s", request_id);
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
        hal_log_err("Failed to allocate memory for auth parameters");
        goto ws_generate_auth_params_finish;
    }

    // 构造URL参数字符串
    snprintf(params, params_len,
             "?botId=%s&sessionId=%s&requestId=%s&accessKeyId=%s"
             "&accessTimestamp=%s&accessNonce=%s&accessVersion=%s&accessSign=%s&splitAudioChunkMs=125",
             auth->botid, session_id, request_id, auth->accessKeyID,
             timestamp_str, nonce, auth->version, signature);

ws_generate_auth_params_finish:
    hal_log_debug("Cleaning up temporary resources");

    if (params) {
        hal_log_info("Authentication parameters generated successfully");
    } else {
        hal_log_err("Failed to generate authentication parameters");
    }
    return params;
}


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
char* base64url_encode(const unsigned char* input, size_t input_len, size_t* output_len) 
{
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