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
 * @brief 生成指定范围内的随机数
 * 
 * @param min 随机数的最小值（包含）
 * @param max 随机数的最大值（包含）
 * @return int 生成的随机数
 */
int random_number(int min, int max);

/**
 * @brief 生成指定长度的随机字符串
 * 
 * @param str 用于存储生成的字符串的字符数组
 * @param length 要生成的字符串长度（不包括结束符）
 * @return int 成功返回0，失败返回-1
 */
int random_string(char *str, int length);

/**
 * @brief 获取当前时间戳（毫秒）
 * 
 * @return uint64_t 返回自系统启动以来的毫秒数
 */
uint64_t get_timestamp_ms(void);

/**
 * @brief 获取当前时间戳（秒）
 * 
 * @return uint64_t 返回自系统启动以来的秒数
 */
uint64_t get_timestamp_sec(void);

/**
 * @brief 生成WebSocket认证参数字符串
 * 
 * @param auth WebSocket认证配置参数
 * @param auth sign
 * @return char* 返回生成的认证参数字符串，调用者负责释放内存。失败返回NULL
 */
char* ws_generate_auth_params(const ws_auth_config *auth, char access_sign[33]);

#ifdef __cplusplus
}
#endif

#endif /* WS_PARAMS_H */