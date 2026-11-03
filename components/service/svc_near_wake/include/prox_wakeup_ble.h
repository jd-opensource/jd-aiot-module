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

/**
 * @brief 初始化 BLE 仲裁通道。
 * @return 0 表示成功，负值表示失败。
 */
int prox_wakeup_ble_init(void);

/**
 * @brief 启动 BLE 邻近设备检测。
 * @return 0 表示成功，负值表示失败。
 */
int prox_wakeup_ble_start(void);

/**
 * @brief 停止 BLE 邻近设备检测。
 * @return 0 表示成功，负值表示失败。
 */
int prox_wakeup_ble_stop(void);

/**
 * @brief 设置本机 BLE 仲裁音量与优先级参数。
 * @param vol_unit 音量值的缩放单位。
 * @param dev_type 本机设备类型。
 * @param net_avai 本机网络是否可用。
 * @param volume 本机参与仲裁的音量值。
 */
void prox_wakeup_ble_set_local_volume(int vol_unit, int dev_type, bool net_avai, float volume);

/**
 * @brief 启动 BLE 仲裁检测窗口。
 * @param cb 检测窗口结束后的仲裁结果回调。
 * @return 0 表示成功，负值表示失败。
 */
int prox_wakeup_ble_start_det_window(det_result_cb_t cb);

#endif
