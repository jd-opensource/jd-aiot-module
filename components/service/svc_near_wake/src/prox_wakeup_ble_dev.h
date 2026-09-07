#ifndef PROX_WAKEUP_BLE_DEV_H
#define PROX_WAKEUP_BLE_DEV_H

#include <stdint.h>

/* 以 MAC 为键，记录 BLE 检测窗口内广播过的邻近设备。 */
typedef struct prox_wakeup_ble_dev {
    struct prox_wakeup_ble_dev *next;
    uint8_t mac[6];
    uint8_t priority;
    float volume;
} prox_wakeup_ble_dev_t;

/** 新增或更新 BLE 邻近设备。 */
prox_wakeup_ble_dev_t *prox_wakeup_ble_dev_add(const uint8_t *mac, uint8_t priority, float volume);
/** 加锁遍历 BLE 邻近设备。 */
void prox_wakeup_ble_dev_foreach(void (*func)(prox_wakeup_ble_dev_t *dev, void *arg), void *arg);
/** 删除全部 BLE 邻近设备。 */
void prox_wakeup_ble_dev_del_all(void);
/** 获取 BLE 邻近设备数量。 */
int prox_wakeup_ble_dev_get_cnt(void);
/** 初始化 BLE 邻近设备表。 */
int prox_wakeup_ble_dev_init(void);
/** 销毁 BLE 邻近设备表。 */
int prox_wakeup_ble_dev_deinit(void);

#endif
