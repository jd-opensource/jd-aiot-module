/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __XMODEM_OTA_H__
#define __XMODEM_OTA_H__

#include <stdint.h>
#include <string.h>
#include "xmodem.h"
#include "xcp_client.h"

void *xmodem_get_handle_ctx(void);

void *xmodem_start(char *fireware_path, size_t fireware_size);

int xmodem_stop(void);

#define XMODEM_OTA_URL_MAX_LEN              (256)
#define XMODEM_OTA_VERSION_MAX_LEN          (32)
#define XMODEM_OTA_TYPE_MAX_LEN             (16)
#define XMODEM_OTA_FIREWARE_NAME_MAX_LEN    (64)
#define XMODEM_OTA_MD5_MAX_LEN              (32)
#define XMODEM_OTA_SHA256_MAX_LEN           (64)

typedef struct {
    char url[XMODEM_OTA_URL_MAX_LEN + 1];
    char version[XMODEM_OTA_VERSION_MAX_LEN + 1];
    char md5[XMODEM_OTA_MD5_MAX_LEN + 1];
    char sha256[XMODEM_OTA_SHA256_MAX_LEN + 1];
    char type[XMODEM_OTA_TYPE_MAX_LEN + 1];
    char fireware_path[XMODEM_OTA_FIREWARE_NAME_MAX_LEN + 1];
    uint32_t crc32;
    uint32_t fireware_size;
} xiot_ota_param_t;

int xmodem_ota_start_at_protocol(void *user_data);

int xiot_check_ota_message(xiot_props_t *p, xiot_ota_param_t *param);

int xmodem_serial_net_start(const char *url, char *md5, void *usr_data);

int xmodem_serial_net_stop(void);

void xmodem_fireware_download_cb(int result, void *user_data);

#endif