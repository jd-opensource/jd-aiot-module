/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef _JOYINSIDE_MUTEX_H
#define _JOYINSIDE_MUTEX_H

typedef struct joyinside_mutex joyinside_mutex_t;

joyinside_mutex_t *joyinside_mutex_create();
void joyinside_mutex_destory(joyinside_mutex_t *mutex);
int joyinside_mutex_lock(joyinside_mutex_t *mutex);
int joyinside_mutex_unlock(joyinside_mutex_t *mutex);
int joyinside_mutex_trylock(joyinside_mutex_t *mutex);

#endif
