#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>

#include "global.h"
#include "cloud.h"
#include "wifi_manager.h"
#include "dev_info.h"

#include "hal_log.h"

/* 错误码定义 */
#define GLOBAL_CONFIG_OK                0
#define GLOBAL_CONFIG_ERR_INVALID_PARAM -1
#define GLOBAL_CONFIG_ERR_MEMORY        -2
#define GLOBAL_CONFIG_ERR_STORAGE       -3
#define GLOBAL_CONFIG_ERR_NOT_INIT      -4
#define GLOBAL_CONFIG_ERR_BUFFER_TOO_SMALL -5

#define MAX_CERT_TOKEN_LEN     256
#define MAX_BOTID_LEN          64
#define MAX_DID_LEN            24
#define MAX_DEV_CERT_LEN       1024
#define MAX_PRIV_KEY_LEN       512
#define MAX_SERVER_LEN         256
#define MAX_DEVICE_TOKEN_LEN   256
#define MAX_AI_CONFIG_STR_LEN  256

// #define TEST_DEVICE_TOKEN       "53afd59452845ac8c768035e0dfc625"
// #define TEST_BOTID              "e5f16ff7259b459a98635809721868f8\0"
// #define TEST_DEV_DID		    "00@10wC3"
#define TEST_DEVICE_TOKEN       "a99f55c00d28xa8f81Va16e34l9fed76"
#define TEST_BOTID              "0f37e151f3a64452863803195da98dfd\0"
#define TEST_DEV_DID            "00@0fxVl"
#if 0
#define TEST_XCP_DEV_CRT_PEM                                                  \
    "-----BEGIN CERTIFICATE-----\n"                                      \
    "MIIBXDCCAQECBADk4eMwCgYIKoZIzj0EAwIwODELMAkGA1UEBhMCQ04xFjAUBgNV\n" \
    "BAoMDUpEIFhJT1QgQ2xvdWQxETAPBgNVBAMMCCouamQuY29tMCAXDTI1MTAyNzA4\n" \
    "MTYyMVoYDzIwNzUxMDE1MDgxNjIxWjA2MQswCQYDVQQGEwJDTjEUMBIGA1UECgwL\n" \
    "SkQgREVWSUNFXzExETAPBgNVBAMMCDAwQDEwd0MzMFkwEwYHKoZIzj0CAQYIKoZI\n" \
    "zj0DAQcDQgAEPraXn6mSwO8i1imssk3+MI10KdMqivzUUj00J+OqBuHniMYXxIwN\n" \
    "Wxc9lnO1p8g50+8Wjr5jPX4FZea5BPsfmDAKBggqhkjOPQQDAgNJADBGAiEAshh8\n" \
    "s3PzDM93H3AcHaJAGMnCYap0IX8GOU4QazjOoegCIQDTMK8LKeGmpRzlFAMtfshH\n" \
    "12tmti6pddKvpHg90OFINg==\n" \
    "-----END CERTIFICATE-----\n"
#endif
#define TEST_XCP_DEV_CRT_PEM                                                  \
    "-----BEGIN CERTIFICATE-----\n"                                      \
    "MIIBWjCCAQECBACYl1UwCgYIKoZIzj0EAwIwODELMAkGA1UEBhMCQ04xFjAUBgNV\n" \
    "BAoMDUpEIFhJT1QgQ2xvdWQxETAPBgNVBAMMCCouamQuY29tMCAXDTI1MTEwNTA0\n" \
    "MzYxOVoYDzIwNzUxMDI0MDQzNjE5WjA2MQswCQYDVQQGEwJDTjEUMBIGA1UECgwL\n" \
    "SkQgREVWSUNFXzExETAPBgNVBAMMCDAwQDBmeFZsMFkwEwYHKoZIzj0CAQYIKoZI\n" \
    "zj0DAQcDQgAED/cbKFN9YKFrnWmmwnpU1MP40uGxe0OvsZxHBPL+eFhJa4oljXVR\n" \
    "7TPbXCCqSuMNiqp52ZkY8Nubqg1NUt20LDAKBggqhkjOPQQDAgNHADBEAiA0QgzP\n" \
    "vcquVp1Y73rjCyae8eyQsS8aa0kvc5hey+coBwIgZwkz2LaNnBuAe1SUKQdrawkm\n" \
    "Ch+J9pRkPAiBu+LYN8k=\n" \
    "-----END CERTIFICATE-----"
#if 0
#define TEST_XCP_PRIV_KEY_PEM                                                 \
    "-----BEGIN EC PRIVATE KEY-----\n"                                   \
    "MHcCAQEEIDA+2gydUay9fBkn85bNIUzV1/XH8BiD56HZ4jSI5RpRoAoGCCqGSM49\n" \
    "AwEHoUQDQgAEPraXn6mSwO8i1imssk3+MI10KdMqivzUUj00J+OqBuHniMYXxIwN\n" \
    "Wxc9lnO1p8g50+8Wjr5jPX4FZea5BPsfmA==\n" \
    "-----END EC PRIVATE KEY-----\n"
#endif
#define TEST_XCP_PRIV_KEY_PEM                                                 \
    "-----BEGIN EC PRIVATE KEY-----\n"                                   \
    "MHcCAQEEIJ83CtOYg7NTxgT1RWHbT0XuoHDfqB46wzrmjMeVkXZOoAoGCCqGSM49\n" \
    "AwEHoUQDQgAED/cbKFN9YKFrnWmmwnpU1MP40uGxe0OvsZxHBPL+eFhJa4oljXVR\n" \
    "7TPbXCCqSuMNiqp52ZkY8Nubqg1NUt20LA==\n" \
    "-----END EC PRIVATE KEY-----"

#define TEST_SERVER_URL     "test-cert-xiot-device-accesspoint.jd.com:2000"
#define DEVICE_TYPE         "urn:jd-spec:device:air-conditioner:00000005:jd:mhbkwy0521013515cw:1"

typedef struct {
    char cert_token[MAX_CERT_TOKEN_LEN + 1];      ///< 证书令牌
    char botid[MAX_BOTID_LEN + 1];                ///< 机器人ID
    char did[MAX_DID_LEN + 1];                    ///< 设备ID
    char dev_cert[MAX_DEV_CERT_LEN + 1];          ///< 设备证书
    char priv_key[MAX_PRIV_KEY_LEN + 1];          ///< 私钥
    char server_url[MAX_SERVER_LEN + 1];          ///< 连接地址
    char ai_config_str[MAX_AI_CONFIG_STR_LEN + 1];///< AI配置字符串
    bool initialized;                             ///< 初始化标志
} global_config_t;

static global_config_t g_config = {0};

static char g_device_token[33];

static int g_wifi_status = WIFI_TIMEOUT_CLOSE_LED;

/**
 * @brief 验证字符串参数的有效性
 * 
 * @param str 待验证的字符串
 * @param max_len 最大允许长度（不包括终止符）
 * @return true 参数有效
 * @return false 参数无效
 */
static bool validate_string_param(const char *str, size_t max_len)
{
    if (str == NULL) {
        return false;
    }
    
    size_t len = strlen(str);
    if (len == 0 || len > max_len) {
        return false;
    }
    
    return true;
}

/**
 * @brief 安全地复制字符串到目标缓冲区
 * 
 * @param dest 目标缓冲区
 * @param src 源字符串
 * @param dest_size 目标缓冲区大小
 * @return GLOBAL_CONFIG_OK 成功
 * @return GLOBAL_CONFIG_ERR_INVALID_PARAM 参数无效
 * @return GLOBAL_CONFIG_ERR_BUFFER_TOO_SMALL 缓冲区太小
 */
static int safe_string_copy(char *dest, const char *src, size_t dest_size)
{
    if (dest == NULL || src == NULL || dest_size == 0) {
        return GLOBAL_CONFIG_ERR_INVALID_PARAM;
    }
    
    size_t src_len = strlen(src);
    if (src_len >= dest_size) {
        return GLOBAL_CONFIG_ERR_BUFFER_TOO_SMALL;
    }
    
    strncpy(dest, src, dest_size - 1);
    dest[dest_size - 1] = '\0';  // 确保字符串终止
    
    return GLOBAL_CONFIG_OK;
}

/**
 * @brief 初始化全局配置
 * 
 * 从持久化存储中加载所有配置项到内存中。如果某个配置项不存在，
 * 将记录警告信息并返回相应的错误码。
 * 
 * @return GLOBAL_CONFIG_OK 初始化成功
 * @return GLOBAL_CONFIG_ERR_STORAGE 存储访问失败
 */
int global_config_init(void)
{
    int ret = 0;
    int error_count = 0;
    memset(&g_config, 0, sizeof(g_config));

    hal_log_info("Initializing global configuration...");
    
    ret = get_device_token(g_config.cert_token);
    if (ret != 0) {
        hal_log_warn("Device token not saved! Need rebinding...");
        error_count++;
    } else {
        hal_log_info("Device token loaded successfully");
    }

    ret = get_botid(g_config.botid);
    if (ret != 0) {
        hal_log_warn("Bot ID not saved! Need rebinding...");
        error_count++;
    } else {
        hal_log_info("Bot ID loaded successfully");
    }

    ret = get_dev_did(g_config.did);
    if (ret != 0) {
        hal_log_warn("Device ID not saved! Need re-registration...");
        error_count++;
    } else {
        hal_log_info("Device ID loaded successfully");
    }
    
    ret = get_dev_cert(g_config.dev_cert);
    if (ret != 0) {
        hal_log_warn("Device certificate not saved! Need re-registration...");
        error_count++;
    } else {
        hal_log_info("Device certificate loaded successfully");
    }

    // 加载私钥
    ret = get_private_key(g_config.priv_key);
    if (ret != 0) {
        hal_log_warn("Private key not saved! Need re-registration...");
        error_count++;
    } else {
        hal_log_info("Private key loaded successfully");
    }

    ret = get_server_url(g_config.server_url);
    if (ret != 0) {
        hal_log_warn("Server URL not saved! Need re-registration...");
        error_count++;
    } else {
        hal_log_info("Server URL loaded successfully");
    }

    ret = get_config_ai_voice_config_str(g_config.ai_config_str);
    if (ret != 0) {
        hal_log_warn("AI config string not saved! Need re-registration...");
        error_count++;
    } else {
        hal_log_info("AI config string loaded successfully");
    }

    g_config.initialized = true;
    
    if (error_count > 0) {
        hal_log_warn("Global config initialized with %d errors", error_count);
        return (error_count >= 3) ? GLOBAL_CONFIG_ERR_STORAGE : -error_count;
    }
    
    hal_log_info("Global configuration initialized successfully");
    return GLOBAL_CONFIG_OK;
}


void global_config_deinit(void)
{
    if (!g_config.initialized) {
        hal_log_warn("Global config not initialized, skip deinit");
        return;
    }
    hal_log_info("Deinitializing global configuration...");
    
    memset(g_config.cert_token, 0, sizeof(g_config.cert_token));
    memset(g_config.botid, 0, sizeof(g_config.botid));
    memset(g_config.did, 0, sizeof(g_config.did));
    memset(g_config.dev_cert, 0, sizeof(g_config.dev_cert));
    memset(g_config.priv_key, 0, sizeof(g_config.priv_key));
    memset(g_config.server_url, 0, sizeof(g_config.server_url));
    
    g_config.initialized = false;
    hal_log_info("Global configuration deinitialized successfully");
}


char *global_cert_token_get(void)
{
    if (!g_config.initialized) {
        hal_log_err("Global config not initialized");
        return NULL;
    }
    
    return g_config.cert_token[0] ? g_config.cert_token : NULL;
}

char *global_botid_get(void)
{
    if (!g_config.initialized) {
        hal_log_err("Global config not initialized");
        return NULL;
    }
    
    return g_config.botid[0] ? g_config.botid : NULL;
}

char *global_did_get(void)
{
    if (!g_config.initialized) {
        hal_log_err("Global config not initialized");
        return NULL;
    }
    
    return g_config.did[0] ? g_config.did : NULL;
}

char *global_dev_cert_get(void)
{
    if (!g_config.initialized) {
        hal_log_err("Global config not initialized");
        return NULL;
    }
    
    return g_config.dev_cert[0] ? g_config.dev_cert : NULL;
}

char *global_private_key_get(void)
{
    if (!g_config.initialized) {
        hal_log_err("Global config not initialized");
        return NULL;
    }
    
    return g_config.priv_key[0] ? g_config.priv_key : NULL;
}

char *global_server_url_get(void)
{
    if (!g_config.initialized) {
        hal_log_err("Global config not initialized");
        return NULL;
    }
    
    return g_config.server_url[0] ? g_config.server_url : NULL;
}

/**
 * @brief 设置设备令牌
 * 
 * @param token 设备令牌字符串
 * @return GLOBAL_CONFIG_OK 设置成功
 * @return GLOBAL_CONFIG_ERR_INVALID_PARAM 参数无效
 * @return GLOBAL_CONFIG_ERR_NOT_INIT 未初始化
 * @return GLOBAL_CONFIG_ERR_STORAGE 存储失败
 */
int global_cert_token_set(const char *token)
{
    if (!g_config.initialized) {
        hal_log_err("Global config not initialized");
        return GLOBAL_CONFIG_ERR_NOT_INIT;
    }
    
    if (!validate_string_param(token, MAX_CERT_TOKEN_LEN)) {
        hal_log_err("Invalid device token parameter");
        return GLOBAL_CONFIG_ERR_INVALID_PARAM;
    }
    
    // 安全复制到静态缓冲区
    int ret = safe_string_copy(g_config.cert_token, token, sizeof(g_config.cert_token));
    if (ret != GLOBAL_CONFIG_OK) {
        hal_log_err("Failed to copy device token: %d", ret);
        return ret;
    }
    
    ret = set_device_token(token);
    if (ret != ESP_OK) {
        hal_log_err("Failed to save device token to storage: %d", ret);
        memset(g_config.cert_token, 0, sizeof(g_config.cert_token));
        return GLOBAL_CONFIG_ERR_STORAGE;
    }
    
    hal_log_info("Device token set successfully");
    return GLOBAL_CONFIG_OK;
}

/**
 * @brief 设置机器人ID
 * 
 * @param botid 机器人ID字符串
 * @return GLOBAL_CONFIG_OK 设置成功
 * @return GLOBAL_CONFIG_ERR_INVALID_PARAM 参数无效
 * @return GLOBAL_CONFIG_ERR_NOT_INIT 未初始化
 * @return GLOBAL_CONFIG_ERR_STORAGE 存储失败
 */
int global_botid_set(const char *botid)
{
    if (!g_config.initialized) {
        hal_log_err("Global config not initialized");
        return GLOBAL_CONFIG_ERR_NOT_INIT;
    }
    
    if (!validate_string_param(botid, MAX_BOTID_LEN)) {
        hal_log_err("Invalid bot ID parameter");
        return GLOBAL_CONFIG_ERR_INVALID_PARAM;
    }
    
    int ret = safe_string_copy(g_config.botid, botid, sizeof(g_config.botid));
    if (ret != GLOBAL_CONFIG_OK) {
        hal_log_err("Failed to copy bot ID: %d", ret);
        return ret;
    }
    
    ret = set_botid(botid);
    if (ret != ESP_OK) {
        hal_log_err("Failed to save bot ID to storage: %d", ret);
        memset(g_config.botid, 0, sizeof(g_config.botid));
        return GLOBAL_CONFIG_ERR_STORAGE;
    }
    
    hal_log_info("Bot ID set successfully");
    return GLOBAL_CONFIG_OK;
}

/**
 * @brief 设置设备ID
 * 
 * @param did 设备ID字符串
 * @return GLOBAL_CONFIG_OK 设置成功
 * @return GLOBAL_CONFIG_ERR_INVALID_PARAM 参数无效
 * @return GLOBAL_CONFIG_ERR_NOT_INIT 未初始化
 * @return GLOBAL_CONFIG_ERR_STORAGE 存储失败
 */
int global_did_set(const char *did)
{
    if (!g_config.initialized) {
        hal_log_err("Global config not initialized");
        return GLOBAL_CONFIG_ERR_NOT_INIT;
    }
    
    if (!validate_string_param(did, MAX_DID_LEN)) {
        hal_log_err("Invalid device ID parameter");
        return GLOBAL_CONFIG_ERR_INVALID_PARAM;
    }
    
    int ret = safe_string_copy(g_config.did, did, sizeof(g_config.did));
    if (ret != GLOBAL_CONFIG_OK) {
        hal_log_err("Failed to copy device ID: %d", ret);
        return ret;
    }
    
    ret = set_dev_did(did);
    if (ret != ESP_OK) {
        hal_log_err("Failed to save device ID to storage: %d", ret);
        memset(g_config.did, 0, sizeof(g_config.did));
        return GLOBAL_CONFIG_ERR_STORAGE;
    }
    
    hal_log_info("Device ID set successfully");
    return GLOBAL_CONFIG_OK;
}

/**
 * @brief 设置设备证书
 * 
 * @param dev_cert 设备证书字符串
 * @return GLOBAL_CONFIG_OK 设置成功
 * @return GLOBAL_CONFIG_ERR_INVALID_PARAM 参数无效
 * @return GLOBAL_CONFIG_ERR_NOT_INIT 未初始化
 * @return GLOBAL_CONFIG_ERR_STORAGE 存储失败
 */
int global_dev_cert_set(const char *dev_cert)
{
    if (!g_config.initialized) {
        hal_log_err("Global config not initialized");
        return GLOBAL_CONFIG_ERR_NOT_INIT;
    }
    
    if (!validate_string_param(dev_cert, MAX_DEV_CERT_LEN)) {
        hal_log_err("Invalid device certificate parameter");
        return GLOBAL_CONFIG_ERR_INVALID_PARAM;
    }
    
    int ret = safe_string_copy(g_config.dev_cert, dev_cert, sizeof(g_config.dev_cert));
    if (ret != GLOBAL_CONFIG_OK) {
        hal_log_err("Failed to copy device certificate: %d", ret);
        return ret;
    }
    
    ret = set_dev_cert(dev_cert);
    if (ret != ESP_OK) {
        hal_log_err("Failed to save device certificate to storage: %d", ret);
        memset(g_config.dev_cert, 0, sizeof(g_config.dev_cert));
        return GLOBAL_CONFIG_ERR_STORAGE;
    }
    
    hal_log_info("Device certificate set successfully");
    return GLOBAL_CONFIG_OK;
}

/**
 * @brief 设置私钥
 * 
 * @param priv_key 私钥字符串
 * @return GLOBAL_CONFIG_OK 设置成功
 * @return GLOBAL_CONFIG_ERR_INVALID_PARAM 参数无效
 * @return GLOBAL_CONFIG_ERR_NOT_INIT 未初始化
 * @return GLOBAL_CONFIG_ERR_STORAGE 存储失败
 */
int global_private_key_set(const char *priv_key)
{
    if (!g_config.initialized) {
        hal_log_err("Global config not initialized");
        return GLOBAL_CONFIG_ERR_NOT_INIT;
    }
    
    if (!validate_string_param(priv_key, MAX_PRIV_KEY_LEN)) {
        hal_log_err("Invalid private key parameter");
        return GLOBAL_CONFIG_ERR_INVALID_PARAM;
    }
    
    int ret = safe_string_copy(g_config.priv_key, priv_key, sizeof(g_config.priv_key));
    if (ret != GLOBAL_CONFIG_OK) {
        hal_log_err("Failed to copy private key: %d", ret);
        return ret;
    }
    
    ret = set_private_key(priv_key);
    if (ret != ESP_OK) {
        hal_log_err("Failed to save private key to storage: %d", ret);
        memset(g_config.priv_key, 0, sizeof(g_config.priv_key));
        return GLOBAL_CONFIG_ERR_STORAGE;
    }
    
    hal_log_info("Private key set successfully");
    return GLOBAL_CONFIG_OK;
}

int global_server_url_set(const char *server_url)
{
    if (!g_config.initialized) {
        hal_log_err("Global config not initialized");
        return GLOBAL_CONFIG_ERR_NOT_INIT;
    }

    if (!validate_string_param(server_url, MAX_PRIV_KEY_LEN)) {
        hal_log_err("Invalid server URL parameter");
        return GLOBAL_CONFIG_ERR_INVALID_PARAM;
    }

    int ret = snprintf(g_config.server_url, sizeof(g_config.server_url), "%s/%s/%s", server_url, g_config.did, DEVICE_TYPE);
    if (ret >= MAX_SERVER_LEN) {
        hal_log_err("Failed to copy server URL: %d", ret);
        return ret;
    }

    ret = set_server_url(g_config.server_url);
    if (ret != ESP_OK) {
        hal_log_err("Failed to save server URL to storage: %d", ret);
        memset(g_config.server_url, 0, sizeof(g_config.server_url));
        return GLOBAL_CONFIG_ERR_STORAGE;
    }

    hal_log_info("Private key set successfully");
    return GLOBAL_CONFIG_OK;
}

char *global_device_token_get(void)
{
    return g_device_token[0]?g_device_token:NULL;
}

int global_device_token_set(const char *token)
{
    if (token) {
        memcpy(g_device_token, token, strlen(token) + 1);
    }
    return 0;
}

char *global_ai_config_get(void)
{
    if (!g_config.initialized) {
        hal_log_err("Global config not initialized");
        return NULL;
    }
    
    return g_config.ai_config_str[0] ? g_config.ai_config_str : NULL;
}

int global_ai_config_set(const char *ai_config)
{
    if (!g_config.initialized) {
        hal_log_err("Global config not initialized");
        return GLOBAL_CONFIG_ERR_NOT_INIT;
    }
    
    if (!validate_string_param(ai_config, MAX_CERT_TOKEN_LEN)) {
        hal_log_err("Invalid ai config string parameter");
        return GLOBAL_CONFIG_ERR_INVALID_PARAM;
    }
    
    // 安全复制到静态缓冲区
    int ret = safe_string_copy(g_config.ai_config_str, ai_config, sizeof(g_config.ai_config_str));
    if (ret != GLOBAL_CONFIG_OK) {
        hal_log_err("Failed to copy ai config string: %d", ret);
        return ret;
    }
    
    ret = set_ai_voice_config_str(ai_config);
    if (ret != ESP_OK) {
        hal_log_err("Failed to save ai config string to storage: %d", ret);
        memset(g_config.ai_config_str, 0, sizeof(g_config.ai_config_str));
        return GLOBAL_CONFIG_ERR_STORAGE;
    }
    
    hal_log_info("AI voice config set successfully");
    return GLOBAL_CONFIG_OK;
}

void wifi_set_connect_status(int status)
{
    if (status < WIFI_TIMEOUT_CLOSE_LED || status >= WIFI_STATUS_MAX) {
        hal_log_warn("Invalid WiFi status: %d", status);
        return;
    }
    
    g_wifi_status = status;
    hal_log_info("WiFi status set to: %d", status);
}

int wifi_get_connect_status(void)
{
    return g_wifi_status;
}


int wifi_reset(void)
{
    g_wifi_status = WIFI_TIMEOUT_CLOSE_LED;
    hal_log_info("WiFi status reset to default");
    return GLOBAL_CONFIG_OK;
}
