#include <stdint.h>
#include <string.h>
#include <ctype.h>

#include "hal_log.h"
#include "dev_info.h"
#include "hal_kv_db.h"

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

int device_server_url_info_set(const char *url)
{
    if (url == NULL) {
        hal_kv_del(KV_SERVER_URL);
        return 0;
    }

    int len = strlen(url) + 1;
    return hal_kv_set(KV_SERVER_URL, url, len);
}
int device_server_url_info_get(char url[XIOT_ADDRESS_MAX_LEN])
{
    int len = XIOT_ADDRESS_MAX_LEN;
    int ret = hal_kv_get(KV_SERVER_URL, url, &len);
    if (ret == 0) {
        url[len] = '\0';
    } else {
        hal_log_debug("no save accesskey");
        return -1;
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