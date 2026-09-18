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
