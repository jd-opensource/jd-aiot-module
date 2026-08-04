#ifndef NIMBLE_GATT_TLS_H
#define NIMBLE_GATT_TLS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * 初始化GATT TLS服务
 * @return 0表示成功，其他值表示错误
 */
int gatt_tls_srv_init(void);

/**
 * 重置GATT TLS连接句柄
 * 在连接断开时调用此函数来重置内部连接状态
 */
void ble_gatt_tls_reset_connection(void);


void start_advertise(void);

int nimble_server_gap_event(struct ble_gap_event *event, void *arg);

#ifdef __cplusplus
}
#endif

#endif /* NIMBLE_GATT_TLS_H */