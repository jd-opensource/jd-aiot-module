#ifndef _GATT_LOWER_TLS_H
#define _GATT_LOWER_TLS_H

#include "aciga_gatt_tls.h"

int lower_trans_open(int conn_id, int mtu, aciga_service_send_cb_t send_cb);

int lower_trans_close(int conn_id);

int lower_trans_send(int conn_id, uint8_t *data, size_t len);

int lower_trans_recv(int conn_id, const uint8_t *data, size_t len);

#endif
