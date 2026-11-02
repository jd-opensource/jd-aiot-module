/*
 * 移植自 v1.6.0 main/prox_wakeup/ble/dev。
 * 邻近设备表由互斥锁保护：扫描回调运行于 NimBLE 主机任务，检测定时器
 * 运行于定时器任务，而 v1.6.0 原实现未加锁。
 */

#include <string.h>
#include <stdlib.h>
#include "utlist.h"
#include "joyinside_log.h"
#include "joyinside_mutex.h"
#include "prox_wakeup_ble_dev.h"

/* 当前模块的日志标签。 */
static const char *TAG = "pw_ble_dev";

/* 保护邻近设备链表并发访问的互斥锁。 */
static joyinside_mutex_t *dev_mutex;

/* 保存检测窗口内邻近设备的链表头。 */
static prox_wakeup_ble_dev_t *prox_dev_list;

/**
 * @brief 将设备追加到邻近设备链表。
 *
 * @param dev 待追加的设备节点。
 * @return 无。
 */
static inline void append_prox_dev(prox_wakeup_ble_dev_t *dev)
{
    LL_APPEND(prox_dev_list, dev);
}

/**
 * @brief 按 MAC 地址查找已缓存设备。
 *
 * @param mac 待查找设备的 MAC 地址。
 * @return 找到时返回设备节点，否则返回 NULL。
 */
static inline prox_wakeup_ble_dev_t *find_prox_dev(const uint8_t *mac)
{
    /* dev 指向当前设备，tmp 暂存下一设备以供安全遍历。 */
    prox_wakeup_ble_dev_t *dev, *tmp;

    LL_FOREACH_SAFE(prox_dev_list, dev, tmp)
    {
        /* 当前设备的 MAC 与目标 MAC 相同时返回该设备。 */
        if (!memcmp(dev->mac, mac, sizeof(dev->mac)))
        {
            return dev;
        }
    }
    return NULL;
}

/**
 * @brief 从邻近设备链表移除并释放设备。
 *
 * @param dev 待移除并释放的设备节点。
 * @return 无。
 */
static inline void del_prox_dev(prox_wakeup_ble_dev_t *dev)
{
    LL_DELETE(prox_dev_list, dev);
    free(dev);
}

/**
 * @brief 新增或更新 BLE 邻近设备。
 *
 * @param mac 设备的 MAC 地址。
 * @param priority 设备的唤醒优先级。
 * @param volume 设备检测到的音量值。
 * @return 成功时返回设备节点，内存分配失败时返回 NULL。
 */
prox_wakeup_ble_dev_t *prox_wakeup_ble_dev_add(const uint8_t *mac, uint8_t priority, float volume)
{
    /* 指向待更新或新建的设备节点，并作为函数返回值。 */
    prox_wakeup_ble_dev_t *dev = NULL;

    joyinside_mutex_lock(dev_mutex);

    dev = find_prox_dev(mac);

    /* 未缓存该 MAC 对应的设备时创建新节点。 */
    if (!dev)
    {
        dev = malloc(sizeof(prox_wakeup_ble_dev_t));

        /* 新节点内存分配失败时记录错误并退出。 */
        if (!dev)
        {
            joyinside_log_err(TAG, "malloc prox dev failed\n");
            goto exit;
        }
        memset(dev, 0, sizeof(prox_wakeup_ble_dev_t));
        memcpy(dev->mac, mac, sizeof(dev->mac));
        append_prox_dev(dev);
        joyinside_log_info(TAG,
                           "add new wakeup ble dev, pri:%d, volume:%.2f, mac:%02x:%02x:%02x:%02x:%02x:%02x\n",
                           priority, volume, mac[5], mac[4], mac[3], mac[2], mac[1], mac[0]);
    }

    dev->priority = priority;
    dev->volume = volume;

exit:
    joyinside_mutex_unlock(dev_mutex);
    return dev;
}

/**
 * @brief 加锁遍历 BLE 邻近设备并调用指定回调。
 *
 * @param func 对每个设备节点执行的回调函数。
 * @param arg 透传给回调函数的上下文参数。
 * @return 无。
 */
void prox_wakeup_ble_dev_foreach(void (*func)(prox_wakeup_ble_dev_t *dev, void *arg), void *arg)
{
    joyinside_mutex_lock(dev_mutex);

    /* dev 指向当前设备，tmp 暂存下一设备以供安全遍历。 */
    prox_wakeup_ble_dev_t *dev, *tmp;

    LL_FOREACH_SAFE(prox_dev_list, dev, tmp)
    {
        func(dev, arg);
    }

    joyinside_mutex_unlock(dev_mutex);
}

/**
 * @brief 加锁删除全部 BLE 邻近设备。
 *
 * @return 无。
 */
void prox_wakeup_ble_dev_del_all(void)
{
    joyinside_mutex_lock(dev_mutex);

    /* dev 指向当前待删除设备，tmp 暂存下一设备以供安全遍历。 */
    prox_wakeup_ble_dev_t *dev, *tmp;

    LL_FOREACH_SAFE(prox_dev_list, dev, tmp)
    {
        /* 指向当前设备 MAC，用于输出删除日志。 */
        uint8_t *mac = dev->mac;

        joyinside_log_debug(TAG, "del wakeup ble dev, mac:%02x:%02x:%02x:%02x:%02x:%02x\n",
                            mac[5], mac[4], mac[3], mac[2], mac[1], mac[0]);
        del_prox_dev(dev);
    }
    prox_dev_list = NULL;

    joyinside_mutex_unlock(dev_mutex);
}

/**
 * @brief 加锁统计 BLE 邻近设备数量。
 *
 * @return 当前缓存的 BLE 邻近设备数量。
 */
int prox_wakeup_ble_dev_get_cnt(void)
{
    joyinside_mutex_lock(dev_mutex);

    /* 累计邻近设备链表中的节点数量。 */
    int count = 0;

    /* 供链表计数宏遍历使用的设备节点指针。 */
    prox_wakeup_ble_dev_t *dev;

    LL_COUNT(prox_dev_list, dev, count);

    joyinside_mutex_unlock(dev_mutex);

    return count;
}

/**
 * @brief 创建 BLE 邻近设备表互斥锁。
 *
 * @return 成功返回 0，互斥锁创建失败返回 -1。
 */
int prox_wakeup_ble_dev_init(void)
{
    dev_mutex = joyinside_mutex_create();

    /* 互斥锁创建失败时记录错误并返回失败。 */
    if (!dev_mutex)
    {
        joyinside_log_err(TAG, "Create dev muetx failed.\n");
        return -1;
    }
    return 0;
}

/**
 * @brief 清空邻近设备并销毁设备表互斥锁。
 *
 * @return 始终返回 0。
 */
int prox_wakeup_ble_dev_deinit(void)
{
    /* 互斥锁已创建时才清空设备并销毁互斥锁。 */
    if (dev_mutex)
    {
        prox_wakeup_ble_dev_del_all();
        joyinside_mutex_destroy(dev_mutex);
        dev_mutex = NULL;
    }
    return 0;
}
