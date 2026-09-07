#ifndef PROX_WAKEUP_BLE_H
#define PROX_WAKEUP_BLE_H

#include <stdbool.h>

#include "prox_wakeup_udp.h"   /* 共享 PROX_DEV_TYPE_* 与 det_result_cb_t 协议 */

#define PROX_WAKEUP_BLE_DET_WINDOW_MS (1000)

enum {
    PROX_VOL_UNIT_TYPE_10 = 1,
    PROX_VOL_UNIT_TYPE_100 = 2,
};

/** 初始化 BLE 仲裁通道。 */
int prox_wakeup_ble_init(void);
/** 启动 BLE 邻近设备检测。 */
int prox_wakeup_ble_start(void);
/** 停止 BLE 邻近设备检测。 */
int prox_wakeup_ble_stop(void);
/** 设置本机 BLE 仲裁音量与优先级参数。 */
void prox_wakeup_ble_set_local_volume(int vol_unit, int dev_type, bool net_avai, float volume);
/** 启动 BLE 仲裁检测窗口。 */
int prox_wakeup_ble_start_det_window(det_result_cb_t cb);

#endif
