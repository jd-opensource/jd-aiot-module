#include <stdint.h>
#include <string.h>
#include <ctype.h>

#include "hal_log.h"
#include "dev_info.h"
#include "hal_kv_db.h"
#include "hal_err.h"

int set_info_by_key(char *key, const char *buf, int len)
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
    memcpy(_tmp, buf, len);
    ret = hal_kv_set(key, _tmp, len);
    free(_tmp);
    return ret;
}

int get_info_by_key(char *key, char *buf, int len)
{
    if (!buf || len <= 0) {
        return HAL_ERR_INVALID_ARG;
    }
    int ret = HAL_ERR_OK;
    char *_tmp = (char *)malloc(len);
    if (!_tmp) {
        hal_log_err("OOM at alloc set info(%d).", len);
        return HAL_ERR_NO_MEM;
    }
    int g_len = len;
    
    ret = hal_kv_get(key, _tmp, &g_len);
    if (ret == HAL_ERR_OK) {
        memcpy(buf, _tmp, g_len);
    } else {

    }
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