#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#include "joyinside_log.h"
#include "joyinside_kv.h"

#include "dev_info.h"

#define GLOBAL_CONFIG_OK                        0
#define GLOBAL_CONFIG_ERR_INVALID_PARAM         -1
#define GLOBAL_CONFIG_ERR_MEMORY                -2
#define GLOBAL_CONFIG_ERR_STORAGE               -3
#define GLOBAL_CONFIG_ERR_NOT_INIT              -4
#define GLOBAL_CONFIG_ERR_BUFFER_TOO_SMALL      -5

#define MAX_CERT_TOKEN_LEN     256
#define MAX_BOTID_LEN          64
#define MAX_DID_LEN            24
#define MAX_DEV_CERT_LEN       1024
#define MAX_PRIV_KEY_LEN       512
#define MAX_SERVER_LEN         256
#define MAX_DEVICE_TOKEN_LEN   256
#define MAX_AI_CONFIG_STR_LEN  256

#define TEST_DEVICE_TOKEN       "a99f55c00d28xa8f81Va16e34l9fed76"
#define TEST_BOTID              "0f37e151f3a64452863803195da98dfd\0"
#define TEST_DEV_DID            "00@10wEj"

#define TEST_XCP_DEV_CRT_PEM                                                  \
    "-----BEGIN CERTIFICATE-----\n"                                      \
    "MIIBWzCCAQECBADk4okwCgYIKoZIzj0EAwIwODELMAkGA1UEBhMCQ04xFjAUBgNV\n" \
    "BAoMDUpEIFhJT1QgQ2xvdWQxETAPBgNVBAMMCCouamQuY29tMCAXDTI1MTIxNjA3\n" \
    "MTgyMVoYDzIwNzUxMjA0MDcxODIxWjA2MQswCQYDVQQGEwJDTjEUMBIGA1UECgwL\n" \
    "SkQgREVWSUNFXzExETAPBgNVBAMMCDAwQDEwd0VqMFkwEwYHKoZIzj0CAQYIKoZI\n" \
    "zj0DAQcDQgAEieTADcgsXRh2GfyWbYkeWxatxy9+glfbn8aRgfe+EIE73KyGQbz3\n" \
    "ewoQGdW+fu7Hn3TR1Ajyfpr30UynT3/MvzAKBggqhkjOPQQDAgNIADBFAiEAvA3S\n" \
    "PNHsgO7e3WRtun0GumbDfu2TezOvTPD7vBZ0HvYCIA00I6pYgswwyqwqMjsSINnm\n" \
    "zrdSrDxFCP2AgS0G4zKm\n" \
    "-----END CERTIFICATE-----"


#define TEST_XCP_PRIV_KEY_PEM                                                 \
    "-----BEGIN EC PRIVATE KEY-----\n"                                    \
    "MHcCAQEEIMpUpqMAf3CBQJbskDzsM9qoT8yhGuAPMHrhuEj0YGphoAoGCCqGSM49\n"  \
    "AwEHoUQDQgAEieTADcgsXRh2GfyWbYkeWxatxy9+glfbn8aRgfe+EIE73KyGQbz3\n"  \
    "ewoQGdW+fu7Hn3TR1Ajyfpr30UynT3/Mvw==\n"      \
    "-----END EC PRIVATE KEY-----"

#define TEST_SERVER_URL     "test-cert-xiot-device-accesspoint.jd.com:2000"
#define DEVICE_TYPE         "urn:jd-spec:device:speaker:0000a015:jd:jdzhj01jg:1"
// #define TEST_SERVER_URL     "test-cert-xiot-device-accesspoint.jd.com:2000/00@10wEj/urn:jd-spec:device:air-conditioner:00000005:jd:mhbkwy0521013515cw:1"

typedef struct {
    char cert_token[MAX_CERT_TOKEN_LEN + 1];      ///< 证书令牌
    char botid[MAX_BOTID_LEN + 1];                ///< 机器人ID
    char did[MAX_DID_LEN + 1];                    ///< 设备ID
    char dev_cert[MAX_DEV_CERT_LEN + 1];          ///< 设备证书
    char priv_key[MAX_PRIV_KEY_LEN + 1];          ///< 私钥
    char server_url[MAX_SERVER_LEN + 1];          ///< 连接地址
    // char ai_config_str[MAX_AI_CONFIG_STR_LEN + 1];///< AI配置字符串
    bool initialized;                             ///< 初始化标志
} global_config_t;

static global_config_t g_config = {0};
static char g_device_token[33] = {0};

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
    dest[dest_size - 1] = '\0';
    
    return GLOBAL_CONFIG_OK;
}

#define TEST_MODE       1
int global_config_init(void)
{
    int ret = 0;
    int error_count = 0;
    memset(&g_config, 0, sizeof(g_config));

#if TEST_MODE
    g_config.initialized = true;
    joyinside_log_info("Initializing global configuration...");
    global_cert_token_set(TEST_DEVICE_TOKEN);
    global_botid_set(TEST_BOTID);
    global_did_set(TEST_DEV_DID);
    global_dev_cert_set(TEST_XCP_DEV_CRT_PEM);
    global_private_key_set(TEST_XCP_PRIV_KEY_PEM);
    global_server_url_set(TEST_SERVER_URL);
#else

    joyinside_log_info("Initializing global configuration...");

    
#endif

    g_config.initialized = true;
    if (error_count > 0) {
        joyinside_log_warn("Global config initialized with %d errors", error_count);
        return (error_count >= 3) ? GLOBAL_CONFIG_ERR_STORAGE : -error_count;
    }
    joyinside_log_info("Global configuration initialized successfully");
    return GLOBAL_CONFIG_OK;
}

void global_config_deinit(void)
{
    if (!g_config.initialized) {
        joyinside_log_warn("Global config not initialized, skip deinit");
        return;
    }
    joyinside_log_info("Deinitializing global configuration...");
    
    memset(g_config.cert_token, 0, sizeof(g_config.cert_token));
    memset(g_config.botid, 0, sizeof(g_config.botid));
    memset(g_config.did, 0, sizeof(g_config.did));
    memset(g_config.dev_cert, 0, sizeof(g_config.dev_cert));
    memset(g_config.priv_key, 0, sizeof(g_config.priv_key));
    memset(g_config.server_url, 0, sizeof(g_config.server_url));
    
    g_config.initialized = false;
    joyinside_log_info("Global configuration deinitialized successfully");
}

char *global_cert_token_get(void)
{
    if (!g_config.initialized) {
        joyinside_log_err("Global config not initialized");
        return NULL;
    }
    
    return g_config.cert_token[0] ? g_config.cert_token : NULL;
}

char *global_botid_get(void)
{
    if (!g_config.initialized) {
        joyinside_log_err("Global config not initialized");
        return NULL;
    }
    
    return g_config.botid[0] ? g_config.botid : NULL;
}

char *global_did_get(void)
{
    if (!g_config.initialized) {
        joyinside_log_err("Global config not initialized");
        return NULL;
    }
    
    return g_config.did[0] ? g_config.did : NULL;
}

char *global_dev_cert_get(void)
{
    if (!g_config.initialized) {
        joyinside_log_err("Global config not initialized");
        return NULL;
    }
    
    return g_config.dev_cert[0] ? g_config.dev_cert : NULL;
}

char *global_private_key_get(void)
{
    if (!g_config.initialized) {
        joyinside_log_err("Global config not initialized");
        return NULL;
    }
    
    return g_config.priv_key[0] ? g_config.priv_key : NULL;
}

char *global_server_url_get(void)
{
    if (!g_config.initialized) {
        joyinside_log_err("Global config not initialized");
        return NULL;
    }
    
    return g_config.server_url[0] ? g_config.server_url : NULL;
}

int global_cert_token_set(const char *token)
{
    if (!g_config.initialized) {
        joyinside_log_err("Global config not initialized");
        return GLOBAL_CONFIG_ERR_NOT_INIT;
    }
    
    if (!validate_string_param(token, MAX_CERT_TOKEN_LEN)) {
        joyinside_log_err("Invalid device token parameter");
        return GLOBAL_CONFIG_ERR_INVALID_PARAM;
    }
    
    int ret = safe_string_copy(g_config.cert_token, token, sizeof(g_config.cert_token));
    if (ret != GLOBAL_CONFIG_OK) {
        joyinside_log_err("Failed to copy device token: %d", ret);
        return ret;
    }
    
    int len = strlen(token) + 1;
    ret = joyinside_kv_set(JOYINSIDE_KV_DEVICETOKEN, token, len);
    if (ret != ESP_OK) {
        joyinside_log_err("Failed to save device token to storage: %d", ret);
        memset(g_config.cert_token, 0, sizeof(g_config.cert_token));
        return GLOBAL_CONFIG_ERR_STORAGE;
    }
    
    joyinside_log_info("Device token set successfully");
    return GLOBAL_CONFIG_OK;
}

int global_botid_set(const char *botid)
{
    if (!g_config.initialized) {
        joyinside_log_err("Global config not initialized");
        return GLOBAL_CONFIG_ERR_NOT_INIT;
    }
    
    if (!validate_string_param(botid, MAX_BOTID_LEN)) {
        joyinside_log_err("Invalid bot ID parameter");
        return GLOBAL_CONFIG_ERR_INVALID_PARAM;
    }
    
    int ret = safe_string_copy(g_config.botid, botid, sizeof(g_config.botid));
    if (ret != GLOBAL_CONFIG_OK) {
        joyinside_log_err("Failed to copy bot ID: %d", ret);
        return ret;
    }
    
    int len = strlen(botid) + 1;
    ret = joyinside_kv_set(JOYINSIDE_KV_BOTID, botid, len);
    if (ret != ESP_OK) {
        joyinside_log_err("Failed to save bot ID to storage: %d", ret);
        memset(g_config.botid, 0, sizeof(g_config.botid));
        return GLOBAL_CONFIG_ERR_STORAGE;
    }
    
    joyinside_log_info("Bot ID set successfully");
    return GLOBAL_CONFIG_OK;
}

int global_did_set(const char *did)
{
    if (!g_config.initialized) {
        joyinside_log_err("Global config not initialized");
        return GLOBAL_CONFIG_ERR_NOT_INIT;
    }
    
    if (!validate_string_param(did, MAX_DID_LEN)) {
        joyinside_log_err("Invalid device ID parameter");
        return GLOBAL_CONFIG_ERR_INVALID_PARAM;
    }
    
    int ret = safe_string_copy(g_config.did, did, sizeof(g_config.did));
    if (ret != GLOBAL_CONFIG_OK) {
        joyinside_log_err("Failed to copy device ID: %d", ret);
        return ret;
    }
    
    int len = strlen(did) + 1;
    ret = joyinside_kv_set(JOYINSIDE_KV_DEV_DID, did, len);
    if (ret != ESP_OK) {
        joyinside_log_err("Failed to save device ID to storage: %d", ret);
        memset(g_config.did, 0, sizeof(g_config.did));
        return GLOBAL_CONFIG_ERR_STORAGE;
    }
    
    joyinside_log_info("Device ID set successfully");
    return GLOBAL_CONFIG_OK;
}

int global_dev_cert_set(const char *dev_cert)
{
    if (!g_config.initialized) {
        joyinside_log_err("Global config not initialized");
        return GLOBAL_CONFIG_ERR_NOT_INIT;
    }
    
    if (!validate_string_param(dev_cert, MAX_DEV_CERT_LEN)) {
        joyinside_log_err("Invalid device certificate parameter");
        return GLOBAL_CONFIG_ERR_INVALID_PARAM;
    }
    
    int ret = safe_string_copy(g_config.dev_cert, dev_cert, sizeof(g_config.dev_cert));
    if (ret != GLOBAL_CONFIG_OK) {
        joyinside_log_err("Failed to copy device certificate: %d", ret);
        return ret;
    }
    
    int len = strlen(dev_cert) + 1;
    ret = joyinside_kv_set(JOYINSIDE_KV_DEV_CERT, dev_cert, len);
    if (ret != ESP_OK) {
        joyinside_log_err("Failed to save device certificate to storage: %d", ret);
        memset(g_config.dev_cert, 0, sizeof(g_config.dev_cert));
        return GLOBAL_CONFIG_ERR_STORAGE;
    }
    
    joyinside_log_info("Device certificate set successfully");
    return GLOBAL_CONFIG_OK;
}

int global_private_key_set(const char *priv_key)
{
    if (!g_config.initialized) {
        joyinside_log_err("Global config not initialized");
        return GLOBAL_CONFIG_ERR_NOT_INIT;
    }
    
    if (!validate_string_param(priv_key, MAX_PRIV_KEY_LEN)) {
        joyinside_log_err("Invalid private key parameter");
        return GLOBAL_CONFIG_ERR_INVALID_PARAM;
    }
    
    int ret = safe_string_copy(g_config.priv_key, priv_key, sizeof(g_config.priv_key));
    if (ret != GLOBAL_CONFIG_OK) {
        joyinside_log_err("Failed to copy private key: %d", ret);
        return ret;
    }
    
    int len = strlen(priv_key) + 1;
    ret = joyinside_kv_set(JOYINSIDE_KV_DEV_PRIVATE_KEY, priv_key, len);
    if (ret != ESP_OK) {
        joyinside_log_err("Failed to save private key to storage: %d", ret);
        memset(g_config.priv_key, 0, sizeof(g_config.priv_key));
        return GLOBAL_CONFIG_ERR_STORAGE;
    }
    
    joyinside_log_info("Private key set successfully");
    return GLOBAL_CONFIG_OK;
}

int global_server_url_set(const char *server_url)
{
    if (!g_config.initialized) {
        joyinside_log_err("Global config not initialized");
        return GLOBAL_CONFIG_ERR_NOT_INIT;
    }

    if (!validate_string_param(server_url, MAX_PRIV_KEY_LEN)) {
        joyinside_log_err("Invalid server URL parameter");
        return GLOBAL_CONFIG_ERR_INVALID_PARAM;
    }

    int ret = snprintf(g_config.server_url, sizeof(g_config.server_url), "%s/%s/%s", server_url, g_config.did, DEVICE_TYPE);
    if (ret >= MAX_SERVER_LEN) {
        joyinside_log_err("Failed to copy server URL: %d", ret);
        return ret;
    }

    int len = strlen(server_url) + 1;
    ret = joyinside_kv_set(JOYINSIDE_KV_SERVER_URL, server_url, len);
    if (ret != ESP_OK) {
        joyinside_log_err("Failed to save server URL to storage: %d", ret);
        memset(g_config.server_url, 0, sizeof(g_config.server_url));
        return GLOBAL_CONFIG_ERR_STORAGE;
    }

    joyinside_log_info("Private key set successfully");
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