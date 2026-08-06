#ifndef PROX_WAKEUP_UDP_DEV_H
#define PROX_WAKEUP_UDP_DEV_H

#include <stdint.h>

/* Peers that announced during the detect window, keyed by source IP. */
typedef struct prox_wakeup_udp_dev {
    struct prox_wakeup_udp_dev *next;
    char *ip_addr;
    uint8_t priority;
    int32_t rms;
} prox_wakeup_udp_dev_t;

prox_wakeup_udp_dev_t *prox_wakeup_udp_dev_add(const char *ip_addr, uint8_t priority, int32_t rms);
void prox_wakeup_udp_dev_foreach(void (*func)(prox_wakeup_udp_dev_t *dev, void *arg), void *arg);
void prox_wakeup_udp_dev_del_all(void);
int prox_wakeup_udp_dev_get_cnt(void);
int prox_wakeup_udp_dev_init(void);
int prox_wakeup_udp_dev_deinit(void);

#endif
