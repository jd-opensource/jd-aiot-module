/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <assert.h>
#include <string.h>
#include <stdbool.h>
#include "esp_system.h"
#include "esp_mac.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"

// #include "cloud.h"
#include "hal_http.h"
#include "joyinside_log.h"
#include "esp_ota_ops.h"
#include "ota.h"

#include "mbedtls/md5.h"

static void *_ota_thread;
static char *_url;
static int _img_size;
static int _download_size;
static int _percent;
static int _err;
static ota_cb_t _ota_cb;
static void *_usr_data;
static char *_expected_md5;
static mbedtls_md5_context _md5_ctx;
static bool _md5_initialized;

static ota_type_t _g_ota_action_type = OTA_TYPE_NONE;

ota_type_t ota_active_type_get(void)
{
    return _g_ota_action_type;
}

void ota_active_type_set(ota_type_t type)
{
    _g_ota_action_type = type;
}


static int ota_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    esp_ota_handle_t handle = (esp_ota_handle_t )param;
    if (!_img_size) {
        _img_size = content_length;
        _download_size = 0;
        _percent = 0;

        if (_expected_md5 && strlen(_expected_md5) == 32) {
            mbedtls_md5_init(&_md5_ctx);
            mbedtls_md5_starts(&_md5_ctx);
            _md5_initialized = true;
        }
    }

    esp_err_t err = esp_ota_write(handle, buf, len);
    if (err != ESP_OK) {
        joyinside_log_err("esp_ota_write offset(%d) len(%d) fail", offset, len);
        _err = 1;
        return -1;
    }

    if (_md5_initialized) {
        mbedtls_md5_update(&_md5_ctx, buf, len);
    }
    _download_size += len;
    int perecnt = _download_size * 100 / _img_size;
    if (perecnt - _percent >= 5) {
        _percent = perecnt;
        if (_percent >= 100)
            _percent = 99;
        _ota_cb(_usr_data, OTA_STATE_IN_PROGRESS, 0, _percent);
    }

    return 0;
}

static int verify_md5_checksum(void)
{
    if (!_md5_initialized || !_expected_md5) {
        joyinside_log_info("MD5 verification skipped (no expected MD5)");
        return 0; // 跳过校验
    }
    
    unsigned char calculated_md5[16];
    char calculated_md5_str[33] = {0};
    
    // 完成MD5计算
    mbedtls_md5_finish(&_md5_ctx, calculated_md5);
    mbedtls_md5_free(&_md5_ctx);
    
    // 转换为十六进制字符串
    for (int i = 0; i < 16; i++) {
        sprintf(calculated_md5_str + (i * 2), "%02x", calculated_md5[i]);
    }
    
    joyinside_log_info("Expected MD5: %s", _expected_md5);
    joyinside_log_info("Calculated MD5: %s", calculated_md5_str);
    
    // 比较MD5值
    if (strcasecmp(_expected_md5, calculated_md5_str) == 0) {
        joyinside_log_info("MD5 verification passed");
        return 0;
    } else {
        joyinside_log_err("MD5 verification failed");
        return -1;
    }
}

extern void board_enable(bool enable);
static void ota_thread(void *p)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    assert(part != NULL);

    joyinside_log_info("ota start, heap_caps_get_free_size(MALLOC_CAP_8BIT) = %d", heap_caps_get_free_size(MALLOC_CAP_8BIT));

    int result = 0, ret = 0;
    esp_ota_handle_t handle;
    esp_err_t err = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    assert(err == ESP_OK);

    if (_url) {
        ret = hal_http_download(_url, 0, -1, -1, ota_recv_cb, (void *)handle);

        int retry_cnt = 0;
        while (!_err && (ret != 0) && (_img_size > 0) && (_download_size < _img_size)) {
            ++ retry_cnt;
            if (retry_cnt >= 4) {
                joyinside_log_err("ota retry_cnt(%d) max, fail", retry_cnt);
                break;
            }

            joyinside_log_err("ota fail, retry(%d) next 4000 ms interval", retry_cnt);
            vTaskDelay(pdMS_TO_TICKS(4000));
            ret = hal_http_download(_url, 0, _download_size, _img_size, ota_recv_cb, (void *)handle);
        }

        if ((ret != 0) || (_err != 0)) {
            if (_md5_initialized) {
                mbedtls_md5_free(&_md5_ctx);
                _md5_initialized = false;
            }
            esp_ota_abort(handle);
            result = OTA_STATE_RESULT_DOWNLOAD_FAILED;
        } else {
            int md5_ret = verify_md5_checksum();
            if (md5_ret != 0) {
                joyinside_log_err("MD5 verification failed, aborting OTA");
                esp_ota_abort(handle);
                ret = -1;
                result = OTA_STATE_RESULT_VERFICATION_FAILED;
            } else {
                err = esp_ota_end(handle);
                if (err != ESP_OK) {
                    joyinside_log_err("esp_ota_end err(%d)", err);
                    ret = -1;
                    result = OTA_STATE_RESULT_WRITE_FLASH_FAILED;
                } else {
                    err = esp_ota_set_boot_partition(part);
                    if (err != ESP_OK) {
                        ret = -1;
                        result = OTA_STATE_RESULT_WRITE_FLASH_FAILED;
                        joyinside_log_err("esp_ota_set_boot_partition fail, ret(%d)", err);
                    } else {
                        joyinside_log_info("esp_ota success");
                    }
                }
            }
        }
    } else {
        ret = -1;
        result = OTA_STATE_RESULT_VERSOIN_VERFICATION_FAILED;
    }

    if (ret == 0) {
        _ota_cb(_usr_data, OTA_STATE_SUCCESS, 0, 100);
        joyinside_log_info("ota success, wait system restart after 3 seconds");
        vTaskDelay(pdMS_TO_TICKS(3000));
        board_enable(false);
        esp_restart();
    } else {
        joyinside_log_err("ota fail, end exit");
        _ota_cb(_usr_data, OTA_STATE_FAIL, result, _percent);
        vTaskDelay(pdMS_TO_TICKS(3000));
        board_enable(false);
        esp_restart();
    }

    if (_expected_md5) {
        free(_expected_md5);
        _expected_md5 = NULL;
    }

    if (_md5_initialized) {
        mbedtls_md5_free(&_md5_ctx);
        _md5_initialized = false;
    }

    free(_url);
    _url = NULL;
    _ota_thread = NULL;
    vTaskDeleteWithCaps(NULL);
}


void ota_start(const char *url, ota_cb_t cb, char *md5, void *usr_data)
{
    if (_ota_thread)
        return;

    assert(_url == NULL);
    _url = url?strdup(url):NULL;

    if (md5 && strlen(md5) == 32) {
        _expected_md5 = strdup(md5);
    } else {
        _expected_md5 = NULL;
        if (md5) {
            joyinside_log_warn("Invalid MD5 format, skipping verification");
        }
    }

    _err = 0;
    _img_size = 0;
    _download_size = 0;
    _md5_initialized = false;
    _ota_cb = cb;
    _usr_data = usr_data;
    TaskHandle_t handle;
    // xTaskCreate(ota_thread, "ota", 4096, NULL, 4, &handle);
    xTaskCreatePinnedToCoreWithCaps(ota_thread, "ota", 4 * 1024, NULL, 14, &handle, tskNO_AFFINITY, MALLOC_CAP_INTERNAL);
    _ota_thread = (void *)handle;
}

void *ota_thread_handle_get(void)
{
    return _ota_thread;
}

