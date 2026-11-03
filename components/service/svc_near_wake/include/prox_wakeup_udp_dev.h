/* UDP 仲裁的设备表：以源 IP 为键记录窗口内的邻近设备。 */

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

void prox_wakeup_udp_dev_foreach(void (*func)(prox_wakeup_udp_dev_t *dev, void *arg), void *arg);

void prox_wakeup_udp_dev_del_all(void);

int prox_wakeup_udp_dev_get_cnt(void);

int prox_wakeup_udp_dev_init(void);

int prox_wakeup_udp_dev_deinit(void);

#endif
