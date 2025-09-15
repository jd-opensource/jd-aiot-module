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

int get_dev_info(dev_info_t *info)
{
    int len = sizeof(dev_info_t);
    int ret = hal_kv_get(KV_DEVINFO, info, &len);
    if (ret != 0) {
        return -1;
    }
    if (len != sizeof(dev_info_t)) {
        return -1;
    }
    return 0;
}
int set_dev_info(dev_info_t *info)
{
    return hal_kv_set(KV_DEVINFO, info, sizeof(dev_info_t));
}