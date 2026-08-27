/*
 * prox_wakeup_ble_dev.c �?ported from v1.6.0 main/prox_wakeup/ble/dev.
 * Locked peer table (the v1.6.0 original was unlocked; scan callback runs on
 * the nimble host task while the detect timer runs on the timer task).
 */

#include <string.h>
#include <stdlib.h>
#include "utlist.h"
#include "joyinside_log.h"
#include "joyinside_mutex.h"
#include "prox_wakeup_ble_dev.h"

static const char *TAG = "pw_ble_dev";

static joyinside_mutex_t *dev_mutex;
static prox_wakeup_ble_dev_t *prox_dev_list;

static inline void append_prox_dev(prox_wakeup_ble_dev_t *dev)
{
    /* 将设备追加到邻近设备链表。 */
    LL_APPEND(prox_dev_list, dev);
}

static inline prox_wakeup_ble_dev_t *find_prox_dev(const uint8_t *mac)
{
    /* 按 MAC 地址查找已缓存设备。 */
    prox_wakeup_ble_dev_t *dev, *tmp;
    LL_FOREACH_SAFE(prox_dev_list, dev, tmp)
    {
        if (!memcmp(dev->mac, mac, sizeof(dev->mac))) {
            return dev;
        }
    }
    return NULL;
}

static inline void del_prox_dev(prox_wakeup_ble_dev_t *dev)
{
    /* 从链表移除并释放设备。 */
    LL_DELETE(prox_dev_list, dev);
    free(dev);
}

prox_wakeup_ble_dev_t *prox_wakeup_ble_dev_add(const uint8_t *mac, uint8_t priority, float volume)
{
    /* 新增或更新 BLE 邻近设备。 */
    prox_wakeup_ble_dev_t *dev = NULL;

    joyinside_mutex_lock(dev_mutex);

    dev = find_prox_dev(mac);
    if (!dev) {
        dev = malloc(sizeof(prox_wakeup_ble_dev_t));
        if (!dev) {
            joyinside_log_err(TAG, "malloc prox dev failed\n");
            goto exit;
        }
        memset(dev, 0, sizeof(prox_wakeup_ble_dev_t));
        memcpy(dev->mac, mac, sizeof(dev->mac));
        append_prox_dev(dev);
        joyinside_log_info(TAG, "add new wakeup ble dev, pri:%d, volume:%.2f, mac:%02x:%02x:%02x:%02x:%02x:%02x\n",
                           priority, volume, mac[5], mac[4], mac[3], mac[2], mac[1], mac[0]);
    }

    dev->priority = priority;
    dev->volume = volume;

exit:
    joyinside_mutex_unlock(dev_mutex);
    return dev;
}

void prox_wakeup_ble_dev_foreach(void (*func)(prox_wakeup_ble_dev_t *dev, void *arg), void *arg)
{
    /* 加锁遍历 BLE 邻近设备。 */
    joyinside_mutex_lock(dev_mutex);

    prox_wakeup_ble_dev_t *dev, *tmp;
    LL_FOREACH_SAFE(prox_dev_list, dev, tmp)
    {
        func(dev, arg);
    }

    joyinside_mutex_unlock(dev_mutex);
}

void prox_wakeup_ble_dev_del_all(void)
{
    /* 加锁删除全部 BLE 邻近设备。 */
    joyinside_mutex_lock(dev_mutex);

    prox_wakeup_ble_dev_t *dev, *tmp;
    LL_FOREACH_SAFE(prox_dev_list, dev, tmp)
    {
        uint8_t *mac = dev->mac;
        joyinside_log_debug(TAG, "del wakeup ble dev, mac:%02x:%02x:%02x:%02x:%02x:%02x\n",
                           mac[5], mac[4], mac[3], mac[2], mac[1], mac[0]);
        del_prox_dev(dev);
    }
    prox_dev_list = NULL;

    joyinside_mutex_unlock(dev_mutex);
}

int prox_wakeup_ble_dev_get_cnt(void)
{
    /* 加锁统计 BLE 邻近设备数量。 */
    joyinside_mutex_lock(dev_mutex);

    int count = 0;
    prox_wakeup_ble_dev_t *dev;
    LL_COUNT(prox_dev_list, dev, count);

    joyinside_mutex_unlock(dev_mutex);

    return count;
}

int prox_wakeup_ble_dev_init(void)
{
    /* 创建 BLE 设备表互斥锁。 */
    dev_mutex = joyinside_mutex_create();
    if (!dev_mutex) {
        joyinside_log_err(TAG, "Create dev muetx failed.\n");
        return -1;
    }
    return 0;
}

int prox_wakeup_ble_dev_deinit(void)
{
    /* 清空设备并销毁互斥锁。 */
    if (dev_mutex) {
        prox_wakeup_ble_dev_del_all();
        joyinside_mutex_destroy(dev_mutex);
        dev_mutex = NULL;
    }
    return 0;
}
