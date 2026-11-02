#ifndef PROX_WAKEUP_UDP_DEV_H
#define PROX_WAKEUP_UDP_DEV_H

#include <stdint.h>

/* 以源 IP 为键，记录检测窗口内广播过的邻近设备。 */
typedef struct prox_wakeup_udp_dev
{
    /* 指向链表中的下一设备节点。 */
    struct prox_wakeup_udp_dev *next;
    /* 保存设备的 IP 地址字符串。 */
    char *ip_addr;
    /* 保存设备的唤醒优先级。 */
    uint8_t priority;
    /* 保存设备的唤醒音量值。 */
    int32_t rms;
} prox_wakeup_udp_dev_t;

/**
 * @brief 新增或更新 UDP 邻近设备。
 *
 * @param ip_addr 设备的 IP 地址。
 * @param priority 设备的唤醒优先级。
 * @param rms 设备的唤醒音量值。
 * @return 新增或更新的设备节点；IP 地址为空或内存分配失败时返回 NULL。
 */
prox_wakeup_udp_dev_t *prox_wakeup_udp_dev_add(const char *ip_addr, uint8_t priority, int32_t rms);

/**
 * @brief 加锁遍历 UDP 邻近设备。
 *
 * @param func 逐个处理设备节点的回调函数。
 * @param arg 传递给回调函数的用户参数。
 */
void prox_wakeup_udp_dev_foreach(void (*func)(prox_wakeup_udp_dev_t *dev, void *arg), void *arg);

/**
 * @brief 删除全部 UDP 邻近设备。
 */
void prox_wakeup_udp_dev_del_all(void);

/**
 * @brief 获取 UDP 邻近设备数量。
 *
 * @return 当前缓存的邻近设备数量。
 */
int prox_wakeup_udp_dev_get_cnt(void);

/**
 * @brief 初始化 UDP 邻近设备表。
 *
 * @return 初始化成功返回 0；互斥锁创建失败返回 -1。
 */
int prox_wakeup_udp_dev_init(void);

/**
 * @brief 销毁 UDP 邻近设备表。
 *
 * @return 始终返回 0。
 */
int prox_wakeup_udp_dev_deinit(void);

#endif
