/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __NET_CONFIG_H__
#define __NET_CONFIG_H__

#include "cJSON.h"

typedef void (*netconfig_cb_t)(void *user_data, const char *url, const char *ssid, const char *psk, cJSON *raw_msg);

void *net_config_start(const char *did, int productId, netconfig_cb_t cb, void *user_data);
void *net_config_stop(void *ctx);

#endif
