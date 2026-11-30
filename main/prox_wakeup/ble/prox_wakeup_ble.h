/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef PROX_WAKEUP_BLE_H
#define PROX_WAKEUP_BLE_H

#include <stdbool.h>

enum {
    PROX_DEV_TYPE_S3_MODULE,
    PROX_DEV_TYPE_P2,
    PROX_DEV_TYPE_P5,
};

enum {
    PROX_VOL_UNIT_TYPE_10 = 1,
    PROX_VOL_UNIT_TYPE_100 = 2,
};

#define PROX_WAKEUP_DET_WINDOW_MS (1000)

typedef void (*det_result_cb_t)(bool need_wakeup);

int prox_wakeup_ble_init(void);

int prox_wakeup_ble_start(void);

int prox_wakeup_ble_stop(void);

void prox_wakeup_ble_set_local_volume(int vol_unit, int dev_type, bool net_avai, float volume);

int prox_wakeup_ble_start_det_window(det_result_cb_t cb);

#endif