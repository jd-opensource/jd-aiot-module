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

/**
 * @brief 新增或更新 BLE 邻近设备。
 *
 * @param mac 设备的 MAC 地址。
 * @param priority 设备的唤醒优先级。
 * @param volume 设备检测到的音量值。
 * @return 成功时返回设备节点，内存分配失败时返回 NULL。
 */
prox_wakeup_ble_dev_t *prox_wakeup_ble_dev_add(const uint8_t *mac, uint8_t priority, float volume);

/**
 * @brief 加锁遍历 BLE 邻近设备并调用指定回调。
 *
 * @param func 对每个设备节点执行的回调函数。
 * @param arg 透传给回调函数的上下文参数。
 * @return 无。
 */
void prox_wakeup_ble_dev_foreach(void (*func)(prox_wakeup_ble_dev_t *dev, void *arg), void *arg);

/**
 * @brief 删除全部 BLE 邻近设备。
 *
 * @return 无。
 */
void prox_wakeup_ble_dev_del_all(void);

/**
 * @brief 获取 BLE 邻近设备数量。
 *
 * @return 当前缓存的 BLE 邻近设备数量。
 */
int prox_wakeup_ble_dev_get_cnt(void);

/**
 * @brief 初始化 BLE 邻近设备表。
 *
 * @return 成功返回 0，互斥锁创建失败返回 -1。
 */
int prox_wakeup_ble_dev_init(void);

/**
 * @brief 销毁 BLE 邻近设备表。
 *
 * @return 始终返回 0。
 */
int prox_wakeup_ble_dev_deinit(void);

#endif
