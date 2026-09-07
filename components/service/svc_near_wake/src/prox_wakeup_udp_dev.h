#ifndef PROX_WAKEUP_UDP_DEV_H
#define PROX_WAKEUP_UDP_DEV_H

#include <stdint.h>

/* 以源 IP 为键，记录检测窗口内广播过的邻近设备。 */
typedef struct prox_wakeup_udp_dev {
    struct prox_wakeup_udp_dev *next;
    char *ip_addr;
    uint8_t priority;
    int32_t rms;
} prox_wakeup_udp_dev_t;

/** 新增或更新 UDP 邻近设备。 */
prox_wakeup_udp_dev_t *prox_wakeup_udp_dev_add(const char *ip_addr, uint8_t priority, int32_t rms);
/** 加锁遍历 UDP 邻近设备。 */
void prox_wakeup_udp_dev_foreach(void (*func)(prox_wakeup_udp_dev_t *dev, void *arg), void *arg);
/** 删除全部 UDP 邻近设备。 */
void prox_wakeup_udp_dev_del_all(void);
/** 获取 UDP 邻近设备数量。 */
int prox_wakeup_udp_dev_get_cnt(void);
/** 初始化 UDP 邻近设备表。 */
int prox_wakeup_udp_dev_init(void);
/** 销毁 UDP 邻近设备表。 */
int prox_wakeup_udp_dev_deinit(void);

#endif
