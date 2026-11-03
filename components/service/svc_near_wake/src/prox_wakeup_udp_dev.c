/* ====================== 邻近唤醒 UDP 设备表 框架卡 ======================
 * 职责：按来源 IP 保存邻近设备（优先级、RMS），链表读写都在互斥锁内
 *
 *   来源（入口 1）                  关键链路（本模块）                    去向（出口 2）
 * ① prox_wakeup_udp.c 调用 ─┬─► dev_add ─► 查表并新建或刷新节点 ──────► 设备链表
 *                           ├─► dev_foreach ─► 逐个调用调用方回调 ────► 调用方回调
 *                           ├─► dev_del_all ─► 释放 IP 串与节点 ──────► 设备链表
 *                           └─► dev_get_cnt / dev_init / dev_deinit ─► 计数与锁
 *
 * [前置条件] 先用 dev_init 建好互斥锁；接收任务和定时器任务都会进来，读写都在锁内
 * 时序：dev_init → dev_add → dev_foreach 算胜负 → dev_del_all → dev_deinit
 * 文件职责：prox_wakeup_udp_dev.c 邻近设备链表
 * ====================================================================== */

#include <string.h>
#include <stdlib.h>
#include "utlist.h"
#include "joyinside_log.h"
#include "joyinside_mutex.h"
#include "prox_wakeup_udp_dev.h"

/* 当前模块的日志标签。 */
static const char *TAG = "pw_udp_dev";

/* 保护邻近设备链表并发访问的互斥锁。 */
static joyinside_mutex_t *dev_mutex;
/* 邻近 UDP 设备链表的头指针。 */
static prox_wakeup_udp_dev_t *prox_udp_dev_list;

/**
 * @brief 将设备追加到邻近设备链表。
 *
 * @param dev 待追加的设备节点。
 */
static inline void append_prox_dev(prox_wakeup_udp_dev_t *dev)
{
    LL_APPEND(prox_udp_dev_list, dev);
}

/**
 * @brief 按 IP 地址查找已缓存设备。
 *
 * @param ip_addr 待查找的设备 IP 地址。
 * @return 匹配的设备节点；未找到时返回 NULL。
 */
static inline prox_wakeup_udp_dev_t *find_prox_dev(const char *ip_addr)
{
    /* 当前遍历到的设备节点。 */
    prox_wakeup_udp_dev_t *dev,
                          /* 安全遍历链表时暂存的下一设备节点。 */
                          *tmp;

    LL_FOREACH_SAFE(prox_udp_dev_list, dev, tmp)
    {
        /* 当前节点的 IP 与目标 IP 相同时返回该节点。 */
        if (strcmp(dev->ip_addr, ip_addr) == 0)
        {
            return dev;
        }
    }
    return NULL;
}

/**
 * @brief 从链表移除并释放设备。
 *
 * @param dev 待移除并释放的设备节点。
 */
static inline void del_prox_dev(prox_wakeup_udp_dev_t *dev)
{
    LL_DELETE(prox_udp_dev_list, dev);
    free(dev->ip_addr);
    free(dev);
}

/* 新建一个 UDP 邻近设备节点并挂到链表尾；分配失败返回 NULL。 */
static prox_wakeup_udp_dev_t *prox_udp_dev_create(const char *ip_addr, uint8_t len)
{
    prox_wakeup_udp_dev_t *dev = malloc(sizeof(prox_wakeup_udp_dev_t)); /* 新设备节点 */

    /* 前置条件：节点分配失败时返回 NULL。 */
    if (!dev)
    {
        joyinside_log_err(TAG, "malloc prox udp dev failed\n");
        return NULL;
    }
    memset(dev, 0, sizeof(prox_wakeup_udp_dev_t));

    dev->ip_addr = (char *)malloc(len + 1);
    /* 前置条件：IP 字符串分配失败时释放节点并返回 NULL。 */
    if (!dev->ip_addr)
    {
        free(dev);
        joyinside_log_err(TAG, "malloc ip addr failed\n");
        return NULL;
    }
    strncpy(dev->ip_addr, ip_addr, len);
    dev->ip_addr[len] = '\0';

    append_prox_dev(dev);
    return dev;
}

/**
 * @brief 新增或更新 UDP 邻近设备。
 *
 * @param ip_addr 设备的 IP 地址。
 * @param priority 设备的唤醒优先级。
 * @param rms 设备的唤醒音量值。
 * @return 新增或更新的设备节点；IP 地址为空或内存分配失败时返回 NULL。
 */
prox_wakeup_udp_dev_t *prox_wakeup_udp_dev_add(const char *ip_addr, uint8_t priority, int32_t rms)
{
    prox_wakeup_udp_dev_t *dev = NULL; /* 新增或已存在的目标设备节点 */

    joyinside_mutex_lock(dev_mutex);

    /* 前置条件：IP 地址为空时，既不新增也不更新。 */
    uint8_t len = strlen(ip_addr);
    if (len == 0)
    {
        joyinside_log_err(TAG, "invalid ip addr\n");
        goto exit;
    }

    /* 第 1 步：没缓存过这个 IP 时新建节点。 */
    dev = find_prox_dev(ip_addr);
    if (!dev)
    {
        dev = prox_udp_dev_create(ip_addr, len);
        /* 前置条件：新建失败时直接结束。 */
        if (!dev)
        {
            goto exit;
        }
        joyinside_log_info(TAG, "add new wakeup udp dev, pri:%d, rms:%d, ip_addr:%s\n", priority,
                           rms, ip_addr);
    }

    /* 第 2 步：刷新优先级和音量。 */
    dev->priority = priority;
    dev->rms = rms;

exit:
    joyinside_mutex_unlock(dev_mutex);
    return dev;
}

/**
 * @brief 加锁遍历 UDP 邻近设备。
 *
 * @param func 逐个处理设备节点的回调函数。
 * @param arg 传递给回调函数的用户参数。
 */
void prox_wakeup_udp_dev_foreach(void (*func)(prox_wakeup_udp_dev_t *dev, void *arg), void *arg)
{
    joyinside_mutex_lock(dev_mutex);

    /* 当前遍历到的设备节点。 */
    prox_wakeup_udp_dev_t *dev,
                          /* 安全遍历链表时暂存的下一设备节点。 */
                          *tmp;

    LL_FOREACH_SAFE(prox_udp_dev_list, dev, tmp)
    {
        func(dev, arg);
    }

    joyinside_mutex_unlock(dev_mutex);
}

/**
 * @brief 加锁删除全部 UDP 邻近设备。
 */
void prox_wakeup_udp_dev_del_all(void)
{
    joyinside_mutex_lock(dev_mutex);

    /* 当前待删除的设备节点。 */
    prox_wakeup_udp_dev_t *dev,
                          /* 安全遍历链表时暂存的下一设备节点。 */
                          *tmp;

    LL_FOREACH_SAFE(prox_udp_dev_list, dev, tmp)
    {
        joyinside_log_debug(TAG, "del wakeup udp dev, ip_addr:%s\n", dev->ip_addr);
        del_prox_dev(dev);
    }
    prox_udp_dev_list = NULL;

    joyinside_mutex_unlock(dev_mutex);
}

/**
 * @brief 加锁统计 UDP 邻近设备数量。
 *
 * @return 当前缓存的邻近设备数量。
 */
int prox_wakeup_udp_dev_get_cnt(void)
{
    joyinside_mutex_lock(dev_mutex);

    /* 保存链表中的设备节点数量。 */
    int count = 0;
    /* 供链表计数宏遍历使用的设备节点指针。 */
    prox_wakeup_udp_dev_t *dev;

    LL_COUNT(prox_udp_dev_list, dev, count);

    joyinside_mutex_unlock(dev_mutex);

    return count;
}

/**
 * @brief 创建 UDP 设备表互斥锁。
 *
 * @return 初始化成功返回 0；互斥锁创建失败返回 -1。
 */
int prox_wakeup_udp_dev_init(void)
{
    dev_mutex = joyinside_mutex_create();
    /* 互斥锁创建失败时报告初始化失败。 */
    if (!dev_mutex)
    {
        joyinside_log_err(TAG, "Create dev muetx failed.\n");
        return -1;
    }
    return 0;
}

/**
 * @brief 清空设备并销毁互斥锁。
 *
 * @return 始终返回 0。
 */
int prox_wakeup_udp_dev_deinit(void)
{
    /* 互斥锁已创建时清空设备表并释放锁资源。 */
    if (dev_mutex)
    {
        prox_wakeup_udp_dev_del_all();
        joyinside_mutex_destroy(dev_mutex);
        dev_mutex = NULL;
    }
    return 0;
}
