#ifndef NIMBLE_GATT_TLS_H
#define NIMBLE_GATT_TLS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Init the GATT TLS service.
 * @return 0 on success, non-zero on error.
 */
int gatt_tls_srv_init(void);

/**
 * @brief  Reset the GATT TLS connection handle (call on disconnect).
 */
void ble_gatt_tls_reset_connection(void);


void start_advertise(void);

int nimble_server_gap_event(struct ble_gap_event *event, void *arg);

#ifdef __cplusplus
}
#endif

#endif /* NIMBLE_GATT_TLS_H */