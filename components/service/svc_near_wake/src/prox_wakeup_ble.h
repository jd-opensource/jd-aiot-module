#ifndef PROX_WAKEUP_BLE_H
#define PROX_WAKEUP_BLE_H

#include <stdbool.h>

#include "prox_wakeup_udp.h"   /* PROX_DEV_TYPE_* / det_result_cb_t (shared contract) */

#define PROX_WAKEUP_BLE_DET_WINDOW_MS (1000)

enum {
    PROX_VOL_UNIT_TYPE_10 = 1,
    PROX_VOL_UNIT_TYPE_100 = 2,
};

int prox_wakeup_ble_init(void);
int prox_wakeup_ble_start(void);
int prox_wakeup_ble_stop(void);
void prox_wakeup_ble_set_local_volume(int vol_unit, int dev_type, bool net_avai, float volume);
int prox_wakeup_ble_start_det_window(det_result_cb_t cb);

#endif
