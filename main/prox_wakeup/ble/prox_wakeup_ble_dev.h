#ifndef PROX_WAKEUP_BLE_DEV_H
#define PROX_WAKEUP_BLE_DEV_H

#include <stdint.h>

#define BLE_MAC_ADDR_SIZE (6)

typedef struct prox_wakeup_ble_dev {
    struct prox_wakeup_ble_dev *next;
    uint8_t mac[BLE_MAC_ADDR_SIZE];
    uint8_t priority;
    float volume;
} prox_wakeup_ble_dev_t;

prox_wakeup_ble_dev_t *prox_wakeup_ble_dev_add(const uint8_t *mac, uint8_t priority, float volume);

void prox_wakeup_ble_dev_foreach(void (*func)(prox_wakeup_ble_dev_t *dev, void *arg), void *arg);

void prox_wakeup_ble_dev_del_all(void);

int prox_wakeup_ble_dev_get_cnt(void);

#endif
