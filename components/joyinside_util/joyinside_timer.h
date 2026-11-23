/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef _JOYINSIDE_TIMER_H
#define _JOYINSIDE_TIMER_H

#include <stdint.h>

typedef struct joyinside_timer joyinside_timer_t;
typedef void (*joyinside_timer_timeout_fn)(joyinside_timer_t *, void *);


int joyinside_timer_init();
void joyinside_timer_deinit();

int joyinside_timer_start(joyinside_timer_t *timer, uint64_t delay_ms);
void joyinside_timer_free(joyinside_timer_t *timer);
int joyinside_timer_stop(joyinside_timer_t *timer);
int joyinside_timer_reset(joyinside_timer_t *timer, uint64_t delay_ms);

joyinside_timer_t *joyinside_timer_create(char *name,
        uint64_t delay_ms, joyinside_timer_timeout_fn fn, void *params);

void joyinside_timer_debug_check();

#endif