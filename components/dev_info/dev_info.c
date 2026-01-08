#include <stdint.h>
#include <string.h>
#include <ctype.h>

#include "hal_log.h"
#include "dev_info.h"
#include "hal_kv_db.h"
#include "hal_err.h"

int set_info_by_key(char *key, char *buf, int len)
{
    if (!buf || len <= 0) {
        return HAL_ERR_INVALID_ARG;
    }
    int ret = HAL_OK;
    char *_tmp = (char *)malloc(len);
    if (!_tmp) {
        hal_log_err("OOM at alloc get info (%d).", len);
        return HAL_ERR_NO_MEM;
    }
    int g_len = len;
    ret = hal_kv_get(key, _tmp, &g_len);
    if (ret == HAL_OK) {
        memcpy(buf, _tmp, g_len);
    } else { 
        hal_log_warn("get %s form nvs error: %d", key, ret);
    }

    free(_tmp);
    return ret;
}

int get_info_by_key(char *key, char *buf, int len)
{
    if (!buf || len <= 0) {
        return HAL_ERR_INVALID_ARG;
    }
    char *_tmp = (char *)malloc(len);
    if (!_tmp) {
        hal_log_err("OOM at alloc set info(%d).", len);
        return HAL_ERR_NO_MEM;
    }
    memcpy(_tmp, buf, len);
    int ret = hal_kv_set(key, _tmp, len);
    free(_tmp);
    return ret; 
}

int aciga_str_to_hex(const char *src, uint8_t *dst, int len)
{
    for(int i = 0; i < len; i ++) {
        char h1 = src[ 2 * i ];
        char h2 = src[ 2 * i + 1 ];

        char s1 = toupper(h1) - 0x30;//转为大写
        if (s1 > 9)
            s1 -= 7;

        char s2 = toupper(h2) - 0x30;
        if (s2 > 9)
            s2 -= 7;

        dst[i] = s1*16 + s2;
    }
    return 0;
}

int set_bind_user(const char *user)
{
    if (user == NULL) {
        hal_kv_del(KV_BIND);
        return 0;
    }

    int len = strlen(user);
    return hal_kv_set(KV_BIND, user, len);
}
int get_bind_user(char buf[256])
{
    int len = 255;
    int ret = hal_kv_get(KV_BIND, buf, &len);
    if (ret == 0) {
        buf[len] = 0;
    }
    return ret;
}

// 蓝牙遥控器绑定
int set_ble_bind_info(const ble_bind_info_t *bind_info)
{
    if (bind_info == NULL) {
        hal_kv_del(KV_BLE_BIND);
        return 0;
    }
    
    if (bind_info->status >= BLE_BIND_STATUS_MAX) {
        hal_kv_del(KV_BLE_BIND);
        return 0;
    }
    
    return hal_kv_set(KV_BLE_BIND, bind_info, sizeof(ble_bind_info_t));
}

int get_ble_bind_info(ble_bind_info_t *bind_info)
{
    if (bind_info == NULL) {
        return -1;
    }
    
    int len = sizeof(ble_bind_info_t);
    int ret = hal_kv_get(KV_BLE_BIND, bind_info, &len);
    if (ret != 0) {
        // 如果读取失败，设置默认值
        bind_info->status = BLE_BIND_STATUS_FALSE;
        memset(bind_info->mac, 0, sizeof(bind_info->mac));
    }
    return ret;
}

int device_accesskey_info_set(const char *accesskey)
{
    if (accesskey == NULL) {
        hal_kv_del(KV_ACCESSKEY);
        return 0;
    }

    int len = strlen(accesskey) + 1;
    return hal_kv_set(KV_ACCESSKEY, accesskey, len);
}

int device_accesskey_info_get(char accesskay[129])
{
    int len = 129;
    int ret = hal_kv_get(KV_ACCESSKEY, accesskay, &len);
    if (ret == 0) {
        accesskay[len] = '\0';
    } else {
        hal_log_debug("no save accesskey");
        return -1;
    }
    return ret;
}

int set_server_url(const char *server_url)
{
    if (server_url == NULL) {
        hal_kv_del(KV_SERVER_URL);
        return 0;
    }

    int len = strlen(server_url) + 1;
    return hal_kv_set(KV_SERVER_URL, server_url, len);
}

int get_server_url(char server_url[129])
{
    int len = 129;
    int ret = hal_kv_get(KV_SERVER_URL, server_url, &len);
    if (ret == 0) {
        server_url[len] = '\0';
    } else {
        hal_log_debug("no save server_url");
        return -1;
    }
    return ret;
}

int set_device_token(const char *cert_token)
{
    if (cert_token == NULL) {
        hal_kv_del(KV_DEVICE_TOKEN);
        return 0;
    }

    int len = strlen(cert_token) + 1;
    return hal_kv_set(KV_DEVICE_TOKEN, cert_token, len);
}

int get_device_token(char cert_token[129])
{
    int len = 129;
    int ret = hal_kv_get(KV_DEVICE_TOKEN, cert_token, &len);
    if (ret == 0) {
        cert_token[len] = '\0';
    } else {
        hal_log_debug("no save device token");
        return -1;
    }
    return ret;
}

int set_botid(const char *botid)
{
    if (botid == NULL) {
        hal_kv_del(KV_BOTID);
        return 0;
    }

    int len = strlen(botid) + 1;
    return hal_kv_set(KV_BOTID, botid, len);
}

int get_botid(char botid[65])
{
    int len = 65;
    int ret = hal_kv_get(KV_BOTID, botid, &len);
    if (ret == 0) {
        botid[len] = '\0';
    } else {
        hal_log_debug("no save botid");
        return -1;
    }
    return ret;
}

int set_dev_did(const char *did)
{
    if (did == NULL) {
        hal_kv_del(KV_DEV_DID);
        return 0;
    }

    int len = strlen(did) + 1;
    return hal_kv_set(KV_DEV_DID, did, len);

}
int get_dev_did(char did[25])
{
    int len = 25;
    int ret = hal_kv_get(KV_DEV_DID, did, &len);
    if (ret == 0) {
        did[len] = '\0';
    } else {
        hal_log_debug("no save did");
        return -1;
    }
    return ret;
}

int set_dev_cert(const char *cert)
{
    if (cert == NULL) {
        hal_kv_del(KV_DEV_CERT);
        return 0; 
    }
    int len = strlen(cert) + 1;
    return hal_kv_set(KV_DEV_CERT, cert, len);
}
int get_dev_cert(char cert[1025])
{
    int len = 1025;
    int ret = hal_kv_get(KV_DEV_CERT, cert, &len);
    if (ret == 0) {
        cert[len] = '\0';
    } else {
        hal_log_debug("no save cert");
        return -1;
    }
    return ret;
}

int set_private_key(const char *private_key)
{
    if (private_key == NULL) {
        hal_kv_del(KV_DEV_PRIVATE_KEY);
        return 0;
    }
    int len = strlen(private_key) + 1;
    return hal_kv_set(KV_DEV_PRIVATE_KEY, private_key, len);
}
int get_private_key(char private_key[513])
{
    int len = 513;
    int ret = hal_kv_get(KV_DEV_PRIVATE_KEY, private_key, &len);
    if (ret == 0) {
        private_key[len] = '\0';
    } else {
        hal_log_debug("no save private_key");
        return -1;
    }
    return ret;
}

int set_config_request_url(const char *config_request_url)
{
    if (config_request_url == NULL) {
        hal_kv_del(KV_CONFIG_REQUEST_URL);
        return 0;
    }
    int len = strlen(config_request_url) + 1;
    return hal_kv_set(KV_CONFIG_REQUEST_URL, config_request_url, len);
}
int get_config_request_url(char config_request_url[129])
{
    int len = 513;
    int ret = hal_kv_get(KV_CONFIG_REQUEST_URL, config_request_url, &len);
    if (ret == 0) {
        config_request_url[len] = '\0';
    } else {
        hal_log_debug("no save config_request_url");
        return -1;
    }
    return ret;
}

int set_ai_voice_config_str(const char *ai_config)
{
    if (ai_config == NULL) {
        hal_kv_del(KV_AI_CONFIG_STR);
        return 0;
    }
    int len = strlen(ai_config) + 1;
    return hal_kv_set(KV_AI_CONFIG_STR, ai_config, len);
}
int get_config_ai_voice_config_str(char ai_config[257])
{
    int len = 257;
    int ret = hal_kv_get(KV_AI_CONFIG_STR, ai_config, &len);
    if (ret == 0) {
        ai_config[len] = '\0';
    } else {
        hal_log_debug("no save ai_config");
        return -1;
    }
    return ret;
}