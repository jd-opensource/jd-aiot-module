/* 近场唤醒仲裁的 BLE 通道：广播并扫描邻近设备。 */

#ifndef PROX_WAKEUP_BLE_H
#define PROX_WAKEUP_BLE_H

#include <stdbool.h>

#include "prox_wakeup_udp.h"          /* 共享 PROX_DEV_TYPE_* 与 det_result_cb_t 协议 */

/* BLE 仲裁检测窗口时长，单位为毫秒。 */
#define PROX_WAKEUP_BLE_DET_WINDOW_MS (1000)

/* BLE 广播音量值的缩放单位。 */
enum
{
    PROX_VOL_UNIT_TYPE_10 = 1,
    PROX_VOL_UNIT_TYPE_100 = 2,
};

int prox_wakeup_ble_init(void);

int prox_wakeup_ble_start(void);

int prox_wakeup_ble_stop(void);

void prox_wakeup_ble_set_local_volume(int vol_unit, int dev_type, bool net_avai, float volume);

int prox_wakeup_ble_start_det_window(det_result_cb_t cb);

#endif
