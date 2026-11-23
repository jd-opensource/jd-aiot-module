/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <sys/time.h>

#include "joyinside_log.h"
#include "joyinside_kv.h"
#include "joyinside_event.h"
#include "state.h"
#include "dev_info.h"
#include "nimble_app.h"

#include "cloud.h"

#include "esp_err.h"

#include "joyinside_timer.h"
//#include "joyinside_player.h"
#include "audio.h"

#include "joyinside_global.h"

void ble_stop()
{
    joyinside_log_debug(">>> ble stop");
    nimble_app_stop();
}

static void ble_bind_cb(const uint8_t *mac_addr)
{
    joyinside_log_info("remote ble bind success; mac addr: 0x%02x%02x%02x%02x%02x%02x", mac_addr[0], mac_addr[1], mac_addr[2], mac_addr[3], mac_addr[4], mac_addr[5]);
}

static void ble_config_cb(void *usr_data, const char *server_url, 
        const char *cert_token, 
        const char *ssid, 
        const char *psk, 
        const char *timestamp_str,
        void *raw_param)
{
    if (server_url == NULL) {
        server_url = PUBLIC_CONFIG_REQUEST_DEFAULT_URL;
    }
    if (set_info_by_key(JOYINSIDE_KV_CONFIG_REQUEST_URL, server_url, strlen(server_url)) != JOYINSIDE_OK) {
        joyinside_log_err("save config request url error.");
        joyinside_set_event(JOYINSIDE_EVENT_REBOOT);
        return;
    }

    if (cert_token != NULL) {
        int ret = cert_token_set(cert_token);
        if (ret != 0) {
            joyinside_log_warn("save cert token: %s failed, ret = %d", cert_token, ret);
        }
    }

    if (timestamp_str != NULL) {
        uint64_t timestamp = strtoull(timestamp_str, NULL, 10);
        joyinside_log_info("timestamp: %llu",  timestamp);

        struct timeval tv = {
            .tv_sec = timestamp/1000,
            .tv_usec = (timestamp%1000)*1000,
        };

        if (settimeofday(&tv, NULL) != 0) {
            joyinside_log_warn("Failed to set the configure timestamp.");
            //return;
        }

    }
    int ssid_len = strlen(ssid) + 1;
    int ret = joyinside_kv_set(JOYINSIDE_KV_SSID, ssid, ssid_len);
    if (ret != ESP_OK) {
        joyinside_log_err("save ssid to nvs failed");
        joyinside_set_event(JOYINSIDE_EVENT_REBOOT);
        return;
    }

    int psk_len = strlen(psk) + 1;
    ret = joyinside_kv_set(JOYINSIDE_KV_PSK, psk, psk_len);
    if (ret != ESP_OK) {
        joyinside_kv_del(JOYINSIDE_KV_SSID);
        joyinside_log_err("save psk to nvs failed");
        joyinside_set_event(JOYINSIDE_EVENT_REBOOT);
        return;
    }
    joyinside_set_event(JOYINSIDE_EVENT_STOP_BLE);

    app_audio_play_prompt_wav("file://v/d/config_connecting.wav");
    joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK);
    joyinside_timer_free((joyinside_timer_t *)usr_data);

}

void ble_start(unsigned char mac[6], char *did, uint32_t pid, uint16_t model_id, joyinside_timer_t *timer)
{
    joyinside_log_info("module mac: %02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4],mac[5]);
    char dev_name[32];
    snprintf(dev_name, sizeof(dev_name), "JD.IoT.%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4],mac[5]);

    nimble_app_set_cb(ble_config_cb, (void *)timer, 0);
    nimble_app_start(dev_name, did, mac, pid, model_id);
    //nimble_adv_start();

    return;
}
