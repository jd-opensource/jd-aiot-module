/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef PROX_WAKEUP_UDP_H
#define PROX_WAKEUP_UDP_H

#include <stdbool.h>

#define MULTICAST_GROUP_IP  "239.0.0.100"
#define MULTICAST_PORT      10086

#define PROX_WAKEUP_DET_WINDOW_MS (300)

enum {
    PROX_DEV_TYPE_S3_MODULE,
    PROX_DEV_TYPE_P2,
    PROX_DEV_TYPE_P5,
    PROX_DEV_TYPE_OTHERS,
};

typedef void (*det_result_cb_t)(bool need_wakeup);

/** Init of udp.
  * @param none
  * @returns 0: success, others: failure.
  */
int prox_wakeup_udp_init(void);

/** Deinit of udp.
  * @param none
  * @returns 0: success, others: failure.
  */
int prox_wakeup_udp_deinit(void);

/** Set local rms, device type and network capability.
  * @param [in] dev_type Device type.
  * @param [in] net_avai Is network avaliable.
  * @param [in] rms RMS.
  */
void prox_wakeup_udp_set_local_rms(int dev_type, bool net_avai, float rms);

/** Start udp detect window.
  * @param @param [in] cb Callback function when detect result is wakeup.
  * @returns 0: success, others: failure.
  */
int prox_wakeup_udp_start_det_window(det_result_cb_t cb);
#endif
