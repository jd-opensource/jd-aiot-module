/* BLE 仲裁的设备表：以 MAC 为键记录窗口内的邻近设备。 */

#ifndef PROX_WAKEUP_BLE_DEV_H
#define PROX_WAKEUP_BLE_DEV_H

#include <stdint.h>

/* 以 MAC 为键，记录 BLE 检测窗口内广播过的邻近设备。 */
typedef struct prox_wakeup_ble_dev
{
    /* 指向链表中的下一设备节点。 */
    struct prox_wakeup_ble_dev *next;

    /* 保存设备的六字节 MAC 地址。 */
    uint8_t mac[6];

    /* 保存设备参与唤醒仲裁的优先级。 */
    uint8_t priority;

    /* 保存设备检测到的音量值。 */
    float volume;
} prox_wakeup_ble_dev_t;

prox_wakeup_ble_dev_t *prox_wakeup_ble_dev_add(const uint8_t *mac, uint8_t priority, float volume);

void prox_wakeup_ble_dev_foreach(void (*func)(prox_wakeup_ble_dev_t *dev, void *arg), void *arg);

void prox_wakeup_ble_dev_del_all(void);

int prox_wakeup_ble_dev_get_cnt(void);

int prox_wakeup_ble_dev_init(void);

int prox_wakeup_ble_dev_deinit(void);

#endif
