/*
 * 移植自 v1.6.0 main/prox_wakeup/udp/dev。
 * 邻近设备表由互斥锁保护，链表使用 uthash 组件的 utlist 宏。
 */

#include <string.h>
#include <stdlib.h>
#include "utlist.h"
#include "joyinside_log.h"
#include "joyinside_mutex.h"
#include "prox_wakeup_udp_dev.h"

static const char *TAG = "pw_udp_dev";

static joyinside_mutex_t *dev_mutex;
static prox_wakeup_udp_dev_t *prox_udp_dev_list;

/* 将设备追加到邻近设备链表。 */
static inline void append_prox_dev(prox_wakeup_udp_dev_t *dev)
{
    LL_APPEND(prox_udp_dev_list, dev);
}

/* 按 IP 地址查找已缓存设备。 */
static inline prox_wakeup_udp_dev_t *find_prox_dev(const char *ip_addr)
{
    prox_wakeup_udp_dev_t *dev, *tmp;
    LL_FOREACH_SAFE(prox_udp_dev_list, dev, tmp)
    {
        if (strcmp(dev->ip_addr, ip_addr) == 0) {
            return dev;
        }
    }
    return NULL;
}

/* 从链表移除并释放设备。 */
static inline void del_prox_dev(prox_wakeup_udp_dev_t *dev)
{
    LL_DELETE(prox_udp_dev_list, dev);
    free(dev->ip_addr);
    free(dev);
}

/* 新增或更新 UDP 邻近设备。 */
prox_wakeup_udp_dev_t *prox_wakeup_udp_dev_add(const char *ip_addr, uint8_t priority, int32_t rms)
{
    prox_wakeup_udp_dev_t *dev = NULL;

    joyinside_mutex_lock(dev_mutex);

    uint8_t len = strlen(ip_addr);
    if (len == 0) {
        joyinside_log_err(TAG, "invalid ip addr\n");
        goto exit;
    }

    dev = find_prox_dev(ip_addr);
    if (!dev) {
        dev = malloc(sizeof(prox_wakeup_udp_dev_t));
        if (!dev) {
            joyinside_log_err(TAG, "malloc prox udp dev failed\n");
            goto exit;
        }
        memset(dev, 0, sizeof(prox_wakeup_udp_dev_t));

        dev->ip_addr = (char *)malloc(len + 1);
        if (!dev->ip_addr) {
            free(dev);
            dev = NULL;
            joyinside_log_err(TAG, "malloc ip addr failed\n");
            goto exit;
        }
        strncpy(dev->ip_addr, ip_addr, len);
        dev->ip_addr[len] = '\0';

        append_prox_dev(dev);
        joyinside_log_info(TAG, "add new wakeup udp dev, pri:%d, rms:%d, ip_addr:%s\n", priority, rms, ip_addr);
    }

    dev->priority = priority;
    dev->rms = rms;

exit:
    joyinside_mutex_unlock(dev_mutex);
    return dev;
}

/* 加锁遍历 UDP 邻近设备。 */
void prox_wakeup_udp_dev_foreach(void (*func)(prox_wakeup_udp_dev_t *dev, void *arg), void *arg)
{
    joyinside_mutex_lock(dev_mutex);

    prox_wakeup_udp_dev_t *dev, *tmp;
    LL_FOREACH_SAFE(prox_udp_dev_list, dev, tmp)
    {
        func(dev, arg);
    }

    joyinside_mutex_unlock(dev_mutex);
}

/* 加锁删除全部 UDP 邻近设备。 */
void prox_wakeup_udp_dev_del_all(void)
{
    joyinside_mutex_lock(dev_mutex);

    prox_wakeup_udp_dev_t *dev, *tmp;
    LL_FOREACH_SAFE(prox_udp_dev_list, dev, tmp)
    {
        joyinside_log_debug(TAG, "del wakeup udp dev, ip_addr:%s\n", dev->ip_addr);
        del_prox_dev(dev);
    }
    prox_udp_dev_list = NULL;

    joyinside_mutex_unlock(dev_mutex);
}

/* 加锁统计 UDP 邻近设备数量。 */
int prox_wakeup_udp_dev_get_cnt(void)
{
    joyinside_mutex_lock(dev_mutex);

    int count = 0;
    prox_wakeup_udp_dev_t *dev;
    LL_COUNT(prox_udp_dev_list, dev, count);

    joyinside_mutex_unlock(dev_mutex);

    return count;
}

/* 创建 UDP 设备表互斥锁。 */
int prox_wakeup_udp_dev_init(void)
{
    dev_mutex = joyinside_mutex_create();
    if (!dev_mutex) {
        joyinside_log_err(TAG, "Create dev muetx failed.\n");
        return -1;
    }
    return 0;
}

/* 清空设备并销毁互斥锁。 */
int prox_wakeup_udp_dev_deinit(void)
{
    if (dev_mutex) {
        prox_wakeup_udp_dev_del_all();
        joyinside_mutex_destroy(dev_mutex);
        dev_mutex = NULL;
    }
    return 0;
}
