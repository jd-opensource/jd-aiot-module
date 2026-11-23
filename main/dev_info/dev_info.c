/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>

#include <esp_err.h>
#include <esp_system.h>
#include <nvs_flash.h>
#include <esp_mac.h>

#include <mbedtls/base64.h>

#include <esp_heap_caps.h>

#include "joyinside_log.h"
#include "joyinside_kv.h"
#include "joyinside_err.h"

#include "dev_info.h"

#include "joyinside_global.h"

#ifdef TEST
/*
 * 测试设备凭据已从开源版本移除。
 *
 * 进行 TEST 构建时，请在本地分支中填写自有测试设备的证书、私钥、token 与 did，
 * 或通过 NVS / UART 下发；严禁把任何真实凭据提交到公共仓库。
 *
 * Test-device credentials were removed for the open-source release. Fill in your
 * own test certificate, private key, token and DID in a private branch, or
 * provision them through NVS / UART. Never commit real credentials.
 */
#define TEST_DEVICE_TOKEN       ""
#define TEST_BOTID              ""
#define TEST_DEV_DID            ""
#define TEST_XCP_DEV_CRT_PEM    ""
#define TEST_XCP_PRIV_KEY_PEM   ""

#define TEST_SERVER_URL     "test-cert-xiot-device-accesspoint.example.com:2000"
#define DEVICE_TYPE         "urn:jd-spec:device:speaker:0000a015:jd:jdzhj01jg:1"

#endif

int get_info_by_key(char *key, char *buf, int len)
{
    if (!buf || len <= 0) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    int ret = JOYINSIDE_OK;
    char *_tmp = (char *)heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    if (!_tmp) {
        joyinside_log_err("OOM at alloc get info (%d).", len);
        return JOYINSIDE_ERR_NO_MEM;
    }
    memset(_tmp, 0x00, len);
    int g_len = len;

    ret = joyinside_kv_get(key, _tmp, &g_len);
    if ( ret == JOYINSIDE_OK) {        
        memcpy(buf, _tmp, g_len);
    } else {
        //joyinside_log_warn("get %s from nvs error: %d.", key, ret);
    }
    heap_caps_free(_tmp);
    return ret;
}

int set_info_by_key(char *key, char *buf, int len)
{
    if (!buf || len <= 0) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    char *_tmp = (char *)heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    if (!_tmp) {
        joyinside_log_err("OOM at alloc set info(%d).", len);
        return JOYINSIDE_ERR_NO_MEM;
    }
    memcpy(_tmp, buf, len);
    int ret = joyinside_kv_set(key, _tmp, len);
    heap_caps_free(_tmp);
    return ret;
}

static int generate_self_did(char *did, int len)
{
    uint8_t basemac[6] = {0x00};
    ESP_ERROR_CHECK(esp_read_mac(basemac, ESP_MAC_BT));
    //joyinside_base64_encode((unsigned char *)did, len, basemac, sizeof(basemac));
    mbedtls_base64_encode((unsigned char *)did, len, (size_t *)&len, basemac, sizeof(basemac));
    did[len-1] = '\0';
    return JOYINSIDE_OK;
}

info_status_t devinfo_check()
{
    info_status_t status = JOYINSIDE_INFO_STATE_UNKONW;
    #define STRING_MAX 128
    char *tmp = malloc(STRING_MAX);
    if (!tmp) {
        joyinside_log_err("OOM at alloc devinfo tmp buffer.");
        goto devinfo_check_end;
    }

    joyinside_log_info("did: %s", did_get()?did_get():"NULL");
    
    memset(tmp, 0x00, STRING_MAX);
    if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_APPID, tmp, STRING_MAX) != JOYINSIDE_OK) {
        joyinside_log_info("Get the appid info faied");
        status = JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO;
        goto devinfo_check_end;
    }
    joyinside_log_info("appid: %s", tmp);

    memset(tmp, 0x00, STRING_MAX);
    if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID, tmp, STRING_MAX) != JOYINSIDE_OK) {
        joyinside_log_info("Get the accesskeyid info faied");
        status = JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO;
        goto devinfo_check_end;
    }

    memset(tmp, 0x00, STRING_MAX);
    if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT, tmp, STRING_MAX) != JOYINSIDE_OK) {
        joyinside_log_info("Get the accesskeysecert info faied");
        status = JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO;
        goto devinfo_check_end;
    }

    memset(tmp, 0x00, STRING_MAX);
    if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_VENDORID, tmp, STRING_MAX) != JOYINSIDE_OK) {
        joyinside_log_info("Get the vendorid info faied");
        status = JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO;
        goto devinfo_check_end;
    }

    memset(tmp, 0x00, STRING_MAX);
    if (get_info_by_key(JOYINSIDE_KV_SSID, tmp, STRING_MAX) != JOYINSIDE_OK) {
        joyinside_log_info("Get the wifi info faied.");
        status = JOYINSIDE_INFO_STATE_NOT_WIFI;
        goto devinfo_check_end;
    }

    memset(tmp, 0x00, STRING_MAX);
    if (get_info_by_key(JOYINSIDE_KV_DEV_PID, tmp, STRING_MAX) != JOYINSIDE_OK ) {
        joyinside_log_info("Get the device pid info faied");
        status = JOYINSIDE_INFO_STATE_NOT_XIOT_PID;
        goto devinfo_check_end;
    }
    joyinside_log_info("pid: %d", *((int *)tmp));

    memset(tmp, 0x00, STRING_MAX);
    if (get_info_by_key(JOYINSIDE_KV_CONFIG_REQUEST_URL, tmp, STRING_MAX) != JOYINSIDE_OK ) {
        status = JOYINSIDE_INFO_STATE_NOT_XIOT_INFO;
        goto devinfo_check_end;
    }

#if 0
    if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_BOTID, tmp, STRING_MAX) != JOYINSIDE_OK) {
        status = JOYINSIDE_INFO_STATE_NOT_BOTID;
        goto devinfo_check_end;
    }
#endif

    status = JOYINSIDE_INFO_STATE_SUCCESS;
    
devinfo_check_end:

    if (tmp) {
        free(tmp);
    }
    return status;
}