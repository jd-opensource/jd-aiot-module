#ifndef PROX_WAKEUP_BLE_DEV_H
#define PROX_WAKEUP_BLE_DEV_H

#include <stdint.h>

/* Peers that announced during the BLE detect window, keyed by MAC. */
typedef struct prox_wakeup_ble_dev {
    struct prox_wakeup_ble_dev *next;
    uint8_t mac[6];
    uint8_t priority;
    float volume;
} prox_wakeup_ble_dev_t;

prox_wakeup_ble_dev_t *prox_wakeup_ble_dev_add(const uint8_t *mac, uint8_t priority, float volume);
void prox_wakeup_ble_dev_foreach(void (*func)(prox_wakeup_ble_dev_t *dev, void *arg), void *arg);
void prox_wakeup_ble_dev_del_all(void);
int prox_wakeup_ble_dev_get_cnt(void);
int prox_wakeup_ble_dev_init(void);
int prox_wakeup_ble_dev_deinit(void);

#endif
