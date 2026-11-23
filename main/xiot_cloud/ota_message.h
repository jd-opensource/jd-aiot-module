/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __OTA_MESSAGE_H__
#define __OTA_MESSAGE_H__

#include "xcp_client.h"


#define OTA_MD5_STRING_LEN      32

void cloud_ota_state_report(void *usr_dat, int ota_state, int result, int percent);

const char *ac_check_ota(xiot_props_t *p, char *md5);

#endif