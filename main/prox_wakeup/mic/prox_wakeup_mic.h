/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef PROX_WAKEUP_MIC_H
#define PROX_WAKEUP_MIC_H

#include <stdint.h>
#include "rms_config.h"

#define GET_FLOAT(n) (float)(n / 100.0f)

/** Init of data of mic.
  * @param none
  * @returns 0: success, others: failure
  */
int prox_wakeup_mic_init(void);

/** Deinit of data of mic.
  * @param none
  * @returns 0: success, others: failure
  */
int prox_wakeup_mic_deinit(void);

/** Update rms per frame.
  * @param [in] comb_mic_pcm Combined pcm data, include four channels of mic input.
  * @param [in] samples Number of samples of all channels.
  * @param [in] chn_cnt Number of channels.
  */
void prox_wakeup_mic_update_rms(const int16_t *comb_mic_pcm, int samples, uint8_t chn_cnt);

/** Get one fixed rms of several channels mic.
  * @param none
  * @returns rms.
  */
float prox_wakeup_mic_get_fixed_rms(void);

void prox_wakeup_mic_set_rms_params(const prox_wakeup_rms_params *params);

#endif
