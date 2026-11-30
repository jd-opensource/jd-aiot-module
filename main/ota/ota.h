/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __OTA_H__
#define __OTA_H__

enum {
    OTA_STATE_INIT = 0,
    OTA_STATE_IN_PROGRESS,
    OTA_STATE_SUCCESS,
    OTA_STATE_FAIL,
};

enum {
    OTA_STATE_RESULT_SUCCESS = 0,
    OTA_STATE_RESULT_DOWNLOAD_FAILED,
    OTA_STATE_RESULT_VERFICATION_FAILED,
    OTA_STATE_RESULT_UPDATE_FAILED,
    OTA_STATE_RESULT_WRONG_DID,
    OTA_STATE_RESULT_WRITE_FLASH_FAILED,
    OTA_STATE_RESULT_VERSOIN_VERFICATION_FAILED,
    OTA_STATE_RESULT_DUPLICATE_KEY = 16,
    OTA_STATE_RESULT_RECORD_TIMEOUT,
    OTA_STATE_RESULT_INVAILD_PARAMS = 241,
};

typedef enum {
    OTA_TYPE_NONE = 0,
    OTA_TYPE_MODULE,
    OTA_TYPE_MCU,
} ota_type_t;


typedef void (*ota_cb_t)(void *usr_data, int ota_state, int result, int percent);
void ota_start(const char *url, ota_cb_t cb, char *md5, void *usr_data);

ota_type_t ota_active_type_get(void);
void ota_active_type_set(ota_type_t type);

void *ota_thread_handle_get(void);
#endif
