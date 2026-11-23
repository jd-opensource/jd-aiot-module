/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef _JOYINSIDE_EVENT_H
#define _JOYINSIDE_EVENT_H

#include "joyinside_err.h"

/* 事件回调函数 */
typedef void (*joyinside_event_cb_t)(int eventid, void *data);
joyinside_err_t joyinside_event_register(int eventid, joyinside_event_cb_t cb, void *data);
joyinside_err_t joyinside_set_event(int eventid);
joyinside_err_t joyinside_event_init(int new_task);
void joyinside_event_run();
void joyinside_event_finish();

#endif
