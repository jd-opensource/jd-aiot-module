/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef _JOYINSIDE_KV_H
#define _JOYINSIDE_KV_H

void joyinside_kv_init(void);

int joyinside_kv_set(const char *key, const void *val, int len);
int joyinside_kv_get(const char *key, void *buf, int *len);
int joyinside_kv_del(const char *key);

int joyinside_kv_custom_set(const char *namespace_name, const char *key, const void *val, int len);
int joyinside_kv_custom_get(const char *namespace_name, const char *key, void *buf, int *len);
int joyinside_kv_custom_del(const char *namespace_name, const char *key);

int joyinside_kv_erase();
#endif