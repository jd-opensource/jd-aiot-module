#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>

#include "global.h"
#include "cloud.h"
#include "wifi_manager.h"
#include "dev_info.h"
#include "object_model.h"
#include "protocol.h"

#include "hal_log.h"
#include "hal_err.h"

#define MAX_CERT_TOKEN_LEN     256
#define MAX_BOTID_LEN          64
#define MAX_DID_LEN            24
#define MAX_SERVER_LEN         256
#define MAX_AI_CONFIG_STR_LEN  256

#if 0
#define TEST_DEVICE_TOKEN       "a99f55c00d28xa8f81Va16e34l9fed76"
#define TEST_BOTID              "0f37e151f3a64452863803195da98dfd\0"
#define TEST_DEV_DID            "00@0fxVl"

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

#define TEST_XCP_PRIV_KEY_PEM                                                 \
    "-----BEGIN EC PRIVATE KEY-----\n"                                   \
    "MHcCAQEEIJ83CtOYg7NTxgT1RWHbT0XuoHDfqB46wzrmjMeVkXZOoAoGCCqGSM49\n" \
    "AwEHoUQDQgAED/cbKFN9YKFrnWmmwnpU1MP40uGxe0OvsZxHBPL+eFhJa4oljXVR\n" \
    "7TPbXCCqSuMNiqp52ZkY8Nubqg1NUt20LA==\n" \
    "-----END EC PRIVATE KEY-----"

#define TEST_SERVER_URL     "test-cert-xiot-device-accesspoint.jd.com:2000"
#define TEST_DEVICE_TYPE    "urn:jd-spec:device:air-conditioner:00000005:jd:mhbkwy0521013515cw:1"
#endif

typedef struct {
    char *did;
    char *botid;
    char *cert_token;
    char *audio_config_str;
    char *device_token;
    system_status_t state;
} joyinside_global_t;

static joyinside_global_t *_global = NULL;

void global_init(void)
{
    if (_global) {
        return;
    }

    _global = (joyinside_global_t *)malloc(sizeof(joyinside_global_t));
    if (!_global) {
        hal_log_err("OOM at alloc global information.");
        return;
    }
    memset(_global, 0x00, sizeof(joyinside_global_t));
    return;
}

const char *global_did_get(void)
{
    if (!_global) {
        return NULL;
    }

    if (_global->did) 
        return _global->did;
    
    char did[32] = {0x00};
    if (get_info_by_key(KV_DEV_DID, did, sizeof(did)) == HAL_OK) {
        _global->did = strdup(did);
    }

    return _global->did;
}

int global_did_set(char *did)
{
    if (!did) {
        return HAL_ERR_INVALID_ARG;
    }
    const char *old_did = global_did_get();
    if (did && old_did && 
        (strlen(did) == strlen(old_did)) && 
        (strncmp(old_did, did, strlen(did)) == 0)) {
        return HAL_OK;
    }

    if (_global) {
        if ( _global->did ) {
            free(_global->did);
            _global->did = NULL;
        }
        _global->did = strdup(did);
    }
    return set_info_by_key(KV_DEV_DID, did, strlen(did));
}

const char *global_cert_token_get(void)
{
    if (_global) {
        return _global->cert_token;
    }
    return NULL;
}

int global_cert_token_set(const char *token)
{
    if (!token) {
        return HAL_ERR_INVALID_ARG;
    }
    if (!_global) {
        return HAL_ERR_NOT_INIT;
    }
    if (_global->cert_token) {
        free(_global->cert_token);
        _global->cert_token = NULL;
    }
    _global->cert_token = strdup(token);
    return HAL_OK;
}
void global_free_token(void)
{
    if (_global && _global->cert_token) {
        free(_global->cert_token);
        _global->cert_token = NULL;
    }
    return;
}

const char *global_botid_get(void)
{
    if (!_global) {
        return NULL;
    }

    if (_global->botid) 
        return _global->botid;
    
    char botid[65] = {0x00};
    if (get_info_by_key(KV_BOTID, botid, sizeof(botid)) == HAL_OK) {
        _global->botid = strdup(botid);
    }

    return _global->botid;
}

int global_botid_set(char *botid)
{
    if (!botid) {
        return HAL_ERR_INVALID_ARG;
    }
    const char *old_botid = global_botid_get();
    if (botid && old_botid && 
        (strlen(botid) == strlen(old_botid)) && 
        (strncmp(old_botid, botid, strlen(botid)) == 0)) {
        return HAL_OK;
    }

    if (_global) {
        if ( _global->botid ) {
            free(_global->botid);
            _global->botid = NULL;
        }
        _global->botid = strdup(botid);
    }
    return set_info_by_key(KV_BOTID, botid, strlen(botid));
}

const char *global_audio_config_str_get(void)
{
    if (!_global) {
        return NULL;
    }

    if (_global->audio_config_str) 
        return _global->audio_config_str;
    
    char audio_config_str[257] = {0x00};
    if (get_info_by_key(KV_AI_CONFIG_STR, audio_config_str, sizeof(audio_config_str)) == HAL_OK) {
        _global->audio_config_str = strdup(audio_config_str);
    }

    return _global->audio_config_str;
}

int global_audio_config_str_set(char *config)
{
    if (!config) {
        return HAL_ERR_INVALID_ARG;
    }
    const char *old_config = global_audio_config_str_get();
    if (config && old_config && 
        (strlen(config) == strlen(old_config)) && 
        (strncmp(old_config, config, strlen(config)) == 0)) {
        return HAL_OK;
    }

    if (_global) {
        if ( _global->audio_config_str ) {
            free(_global->audio_config_str);
            _global->audio_config_str = NULL;
        }
        _global->audio_config_str = strdup(config);
    }
    return set_info_by_key(KV_AI_CONFIG_STR, config, strlen(config));
}

const char *global_device_token_get(void)
{
    if (!_global) {
        return NULL;
    }

    if (_global->device_token) 
        return _global->device_token;
    
    char device_token[129] = {0x00};
    if (get_info_by_key(KV_DEVICE_TOKEN, device_token, sizeof(device_token)) == HAL_OK) {
        _global->device_token = strdup(device_token);
    }

    return _global->device_token;
}

int global_device_token_set(char *device_token)
{
    if (!device_token) {
        return HAL_ERR_INVALID_ARG;
    }
    const char *old_device_token = global_device_token_get();
    if (device_token && old_device_token && 
        (strlen(device_token) == strlen(old_device_token)) && 
        (strncmp(old_device_token, device_token, strlen(device_token)) == 0)) {
        return HAL_OK;
    }

    if (_global) {
        if ( _global->device_token ) {
            free(_global->device_token);
            _global->device_token = NULL;
        }
        _global->device_token = strdup(device_token);
    }
    return set_info_by_key(KV_DEVICE_TOKEN, device_token, strlen(device_token));
}

int get_system_status(void)
{
    return _global?_global->state:0xFF;
}

void set_system_status(int status)
{
    if (_global && _global->state != status) {
        hal_log_info("System status: %d", status);
        _global->state = status;
        protocol_write_model_status(NULL, 0, NULL);
    }
}