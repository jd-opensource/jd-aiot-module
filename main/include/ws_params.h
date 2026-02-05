#ifndef WS_PARAMS_H
#define WS_PARAMS_H

#include <esp_system.h>
#include <esp_timer.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief WebSocket认证配置参数
 */
typedef struct {
    const char *accessKeyID;      // 应用标识
    const char *accessKeySecret;   // 应用密钥
    const char *botid;            // 机器人标识
    const char *version;          // 认证版本
} ws_auth_config;

/**
 * @brief 生成UUID字符串
 * 
 * @param uuid 用于存储生成的UUID的字符数组，长度应至少为37字节(36个字符+结束符)
 * @return int 成功返回0，失败返回非0值
 */
#define UUID_STRING_LEN 36
int uuid_generate(char uuid[UUID_STRING_LEN+1]);

/**
 * @brief 生成WebSocket认证参数字符串
 * 
 * @param auth WebSocket认证配置参数
 * @param auth sign
 * @return char* 返回生成的认证参数字符串，调用者负责释放内存。失败返回NULL
 */
char* ws_generate_auth_params(const ws_auth_config *auth, char access_sign[33]);

char* base64url_encode(const unsigned char* input, size_t input_len, size_t* output_len);

#ifdef __cplusplus
}
#endif

#endif /* WS_PARAMS_H */