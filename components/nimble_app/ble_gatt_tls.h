#ifndef BLE_GATT_TLS_H
#define BLE_GATT_TLS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * 初始化GATT TLS服务
 * @param psk 预共享密钥
 * @return 0表示成功，其他值表示错误
 */
int gatt_tls_srv_init(const uint8_t *psk);

/**
 * 重置GATT TLS连接句柄
 * 在连接断开时调用此函数来重置内部连接状态
 */
void ble_gatt_tls_reset_connection(void);

int ble_gatt_connection_event_recv(struct ble_gap_event *event, void *arg);

#ifdef __cplusplus
}
#endif

#endif /* BLE_GATT_TLS_H */