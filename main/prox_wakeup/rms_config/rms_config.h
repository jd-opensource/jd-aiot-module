/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef RMS_CONFIG_H
#define RMS_CONFIG_H

#include <stdint.h>
#include "sdkconfig.h"

enum {
    RMS_FUNC_TYPE_LINEAR = 1,     //直线
    RMS_FUNC_TYPE_PARABOLIC = 2,  //抛物线
};

typedef struct {
    uint8_t fcun_type;
    int32_t param1;
    int32_t param2;
    int32_t param3;
} prox_wakeup_rms_params;

extern prox_wakeup_rms_params rms_params_used;

bool rms_config_get_init_enable_state(void);
void rms_config_printf_vendor(void);

#endif
