/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __DEVICE_TIMER_H__
#define __DEVICE_TIMER_H__

#include <stdbool.h>

#include "esp_err.h"

typedef struct timer_prop{
    uint32_t timestamp_sec;
    uint32_t countdown_sec;
    uint32_t timer_id;
    uint32_t piid;
    bool on_off;
    bool valid;
    bool is_countdown;
} timer_prop_t;

#define TIMER_PROP_MAX_NUM          25

int device_set_timer(uint32_t piid, uint32_t timestamp, uint32_t countdown_sec, bool on_off, bool valid);


timer_prop_t *device_get_timer(uint32_t piid);

esp_err_t device_timer_init(void);

int set_timer_props(void);

int get_timer_props(void);

int timer_props_reset(void);


#endif