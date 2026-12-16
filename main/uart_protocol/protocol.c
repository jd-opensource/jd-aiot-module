/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "esp_err.h"
#include "esp_heap_caps.h"

#include "uart_handler.h"
#include "spec_protocol.h"
#include "joyinside_common.h"
#include "joyinside_log.h"
#include "protocol.h"
#include "dev_info.h"
#include "joyinside_kv.h"
#include "joyinside_err.h"

#include "joyinside.h"
#include "object_model.h"
#include "joyinside_event.h"
#include "state.h"
#include "xmodem_ota.h"
#include "uart_factory.h"
#include "ota.h"
#include "joyinside_global.h"

#include "module_spec.h"
#include "board.h"
#include "voiceprint.h"

#include "prox_wakeup_mic.h"
#include "esp_mac.h"

#include <time.h>
#include "sys/time.h"
#include "version.h"

#include "wifi_manager.h"

#define UART_PROTOCOL_DELAY_TIME        (1000)

/**
 * @brief protocol_read_mac 
 * 
 */
void protocol_read_mac(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_BT));
    char payload[30] = {0};
    int actual_len = snprintf(payload, sizeof(payload), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    uart_protocol_raw_send(PROTOCOL_CMD_RAED_MAC_RSP, (uint8_t *)payload, actual_len);
}

void protocol_read_time(uint8_t *data, uint16_t len, void *user_data)
{
#define  TIME_SIZE_MAX        8
    time_t now;
    time(&now);
    uint8_t payload[TIME_SIZE_MAX] = {0};
    int offset = 0;
    PAYLOAD_SET_UINT32(payload, offset, (uint32_t)now);

    uart_protocol_raw_send(PROTOCOL_CMD_READ_TIME_RSP, (uint8_t *)payload, offset);
}

void protocol_read_version(uint8_t *data, uint16_t len, void *user_data)
{
#define VERSION_SIZE_MAX        32
    uint8_t payload[VERSION_SIZE_MAX] = {0};

    int version_len = strlen(FIRM_VERSION);
    if (version_len > VERSION_SIZE_MAX) {
        version_len = VERSION_SIZE_MAX;
        memcpy(payload, FIRM_VERSION, VERSION_SIZE_MAX);
    } else {
        memcpy(payload, FIRM_VERSION, version_len);
    }

    uart_protocol_raw_send(PROTOCOL_CMD_READ_VERSION_RSP, payload, (uint16_t)version_len);
}
void protocol_read_wifi_status(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0x00};
    payload[0] = (uint8_t)system_status_get();

    uart_protocol_raw_send(PROTOCOL_CMD_MODEL_STATUS_RSP, payload, 1);
}

#define TMP_STR_SIZE_MAX    64
void protocol_read_pid(uint8_t *data, uint16_t len, void *user_data)
{
    int payload_len = 0, ret = 0, slen = 0;
    char *payload = heap_caps_malloc(TMP_STR_SIZE_MAX * 5, MALLOC_CAP_SPIRAM);
    if (!payload) {
        joyinside_log_err("OOM at alloc read_pid tmp string");
        goto protocol_read_pid_exit;
    }
    memset(payload, 0x00, TMP_STR_SIZE_MAX * 5);
    char *ptr = payload;
    
    int pid = 0, appid = 0;
    get_info_by_key(JOYINSIDE_KV_DEV_PID, (char *)&pid, sizeof(pid));
    pid = READ_U32_BE((uint8_t *)&pid);
    memcpy(ptr, &pid, sizeof(pid)); ptr += sizeof(pid);
    
    char appid_str[32] = {0x00};
    get_info_by_key(JOYINSIDE_KV_JOYINSIDE_APPID, appid_str, sizeof(appid_str));
    appid = atoi(appid_str);
    appid = READ_U32_BE((uint8_t *)&appid);
    memcpy(ptr, &appid, sizeof(appid)); ptr += sizeof(appid);

    get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID, ptr+1, TMP_STR_SIZE_MAX);
    uint8_t accesskey_id_len = strlen((char *)ptr+1);
    *ptr = accesskey_id_len; ptr += accesskey_id_len + 1;

    get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT, ptr + 1, TMP_STR_SIZE_MAX);
    uint8_t accesskey_secert_len = strlen((char *)ptr+1);
    *ptr = accesskey_secert_len; ptr += accesskey_secert_len + 1;

    get_info_by_key(JOYINSIDE_KV_JOYINSIDE_VENDORID, ptr + 1, TMP_STR_SIZE_MAX);
    uint8_t vendor_id_len = strlen((char *)ptr+1);
    *ptr = vendor_id_len; ptr += vendor_id_len + 1;
    uint8_t feature_version = 0;
    get_info_by_key(JOYINSIDE_KV_DEV_FEATURE_VERSION, (char *)&feature_version, sizeof(feature_version));
    *ptr = feature_version; ptr ++;

    uint16_t model_id = 0;
    get_info_by_key(JOYINSIDE_KV_DEV_MODEL_ID, (char *)&model_id, sizeof(model_id));
    model_id = READ_U16_BE((uint8_t *)&model_id);
    memcpy(ptr, &model_id, sizeof(model_id)); ptr+=sizeof(model_id);

    slen = ptr - payload;

protocol_read_pid_exit:
    
    uart_protocol_raw_send(PROTOCOL_CMD_MODEL_PID_RSP, (uint8_t *)payload, slen);

    if (payload) {
        heap_caps_free(payload);
    }
}

void protocol_net_status_req(uint8_t *data, uint16_t len, void *user_data)
{
#define BUF_MAX 512
    int payload_len = 0, ret = 0, slen = 0;
    uint8_t *payload = (uint8_t *)heap_caps_malloc(BUF_MAX, MALLOC_CAP_SPIRAM);
    if (!payload) {
        joyinside_log_err("OOM at alloc read_pid tmp string");
        return;
    }
    memset(payload, 0x00, BUF_MAX);
    int index = 0;

    payload[index] = 0xff;

    wifi_fail_type_t code = wifi_manager_fail_get();
    payload[index] = code;
    index++;

    uint8_t rssi = wifi_manager_get_rssi();
    payload[index] = rssi; index++;

    char *ip = wifi_manager_get_ip();
    uint8_t ip_len = ip?(uint8_t)strlen(ip):0;
    payload[index] = ip_len; index++;
    if (ip_len > 0) {
        memcpy(payload+index, ip, ip_len);
        index += ip_len;
    }
    
    char *mask = wifi_manager_get_mask();
    uint8_t mask_len = mask?(uint8_t)strlen(mask):0;
    payload[index] = mask_len; index++;
    if (ip_len > 0) {
        memcpy(payload+index, mask, mask_len);
        index += mask_len;
    }

    char *gw = wifi_manager_get_gw();
    uint8_t gw_len = gw?(uint8_t)strlen(gw):0;
    payload[index] = gw_len; index++;
    if (ip_len > 0) {
        memcpy(payload+index, gw, gw_len);
        index += gw_len;
    }

    //ipv6 link local addr
    payload[index] = 0; index++;
    //ipv6 global addr
    payload[index] = 0; index++;
    
    uart_protocol_raw_send(PROTOCOL_CMD_NET_STATUS_RSP, (uint8_t *)payload, index);

    if (payload) {
        heap_caps_free(payload);
    }
}


#define OFFSET_CHECK(offset, len) \
    do { \
        if (offset > len) { \
            payload[0] = 0xFF; \
            goto protocol_exit; \
        } \
    } while(0)

#define default_write 1
void protocol_write_pid(uint8_t *data, uint16_t len, void *user_data)
{
    char *tmp = NULL;
    uint8_t payload[1] = {0x00};
    int change = 0;
    
    uint16_t offset = 0;
    uint32_t pid = READ_U32_BE(&data[offset]);
    offset += 4;
    OFFSET_CHECK(offset, len);

    uint32_t appid = READ_U32_BE(&data[offset]);
    offset += 4;
    OFFSET_CHECK(offset, len);
    
    tmp = heap_caps_malloc((TMP_STR_SIZE_MAX * 4), MALLOC_CAP_SPIRAM);
    if ( !tmp ) {
        joyinside_log_err("OOM at alloc read_pid tmp string");
        payload[0] = 0xFF;
        goto protocol_exit;
    }
    memset(tmp, 0x00, TMP_STR_SIZE_MAX * 4);

    char *accesskey_id = tmp + TMP_STR_SIZE_MAX;
    char *accesskey_secert = accesskey_id + TMP_STR_SIZE_MAX;
    char *vendor_id = accesskey_secert + TMP_STR_SIZE_MAX;

    uint8_t accesskey_id_len = data[offset++];
    memcpy(accesskey_id, &data[offset], accesskey_id_len);
    offset += accesskey_id_len;
    OFFSET_CHECK(offset, len);

    uint8_t accesskey_secert_len = data[offset++];
    memcpy(accesskey_secert, &data[offset], accesskey_secert_len);
    offset += accesskey_secert_len;
    OFFSET_CHECK(offset, len);

    uint8_t vendor_id_len = data[offset++];
    memcpy(vendor_id, &data[offset], vendor_id_len);
    offset += vendor_id_len;
    OFFSET_CHECK(offset, len);

    uint8_t feature_version = data[offset++];

    uint16_t model_id = READ_U16_BE(&data[offset]);
    offset += 2;
    OFFSET_CHECK(offset, len);

    int ret = JOYINSIDE_OK;

    joyinside_log_debug("Set info\n\tpid: %d, appid: %d, feature_version: %d", pid, appid, feature_version);
    joyinside_log_debug("\taccesskey_id(%d): %s\n", accesskey_id_len, accesskey_id);
    joyinside_log_debug("\taccesskey_secert(%d): %s\n", accesskey_secert_len, accesskey_secert);
    joyinside_log_debug("\tvendorid(%d): %s\n", vendor_id_len, vendor_id);
    joyinside_log_debug("\tfeture_version: %d", feature_version);
    joyinside_log_debug("\tmodel_id: %d", model_id);

#ifndef USE_TEST_PID
    int _pid = 0, _need_write = 1;
    ret = get_info_by_key(JOYINSIDE_KV_DEV_PID, (char *)&_pid, sizeof(_pid));
    if ( ret == JOYINSIDE_OK && _pid == pid ) {
        _need_write = 0;
    }
    if (_need_write ) {
        change = 1;
        if (set_info_by_key(JOYINSIDE_KV_DEV_PID, (char *)&pid, sizeof(pid)) != JOYINSIDE_ERR_OK) {
            joyinside_log_err("Save pid error.");
            payload[0] = 0xFF;
            goto protocol_exit;
        }
    }
    
    #define default_write 1

    _need_write = default_write;
    memset(tmp, 0x00, TMP_STR_SIZE_MAX);
    if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_APPID, tmp, TMP_STR_SIZE_MAX) == JOYINSIDE_OK) {
        if (atoi(tmp) == (int)appid) {
            _need_write = 0;
        }
    }
    if (_need_write) {
        change = 1;
        memset(tmp, 0x00, TMP_STR_SIZE_MAX);
        snprintf(tmp, TMP_STR_SIZE_MAX, "%d", (int)appid);
        if (set_info_by_key(JOYINSIDE_KV_JOYINSIDE_APPID, tmp, strlen(tmp)) != JOYINSIDE_OK) {
            joyinside_log_err("Save appid error.");
            payload[0] = 0xFF;
            goto protocol_exit;
        }
    }

    _need_write = default_write;
    memset(tmp, 0x00, TMP_STR_SIZE_MAX);
    if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID, tmp, TMP_STR_SIZE_MAX) == JOYINSIDE_OK) {
        if ((strlen(tmp) == accesskey_id_len) && (strcmp(tmp, accesskey_id) == 0)) {
            _need_write = 0;
        }
    }
    if (_need_write) {
        change = 1;
        if (set_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID, accesskey_id, accesskey_id_len) != JOYINSIDE_OK) {
            joyinside_log_err("Save accesskey_id error.");
            payload[0] = 0xFF;
            goto protocol_exit;
        }
    }

    _need_write = default_write;
    memset(tmp, 0x00, TMP_STR_SIZE_MAX);
    if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT, tmp, TMP_STR_SIZE_MAX) == JOYINSIDE_OK) {
        if ((strlen(tmp) == accesskey_secert_len) && (strcmp(tmp, accesskey_secert) == 0)) {
            _need_write = 0;
        }
    }
    if (_need_write) {
        change = 1;
        if (set_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT, accesskey_secert, accesskey_secert_len) != JOYINSIDE_OK) {
            joyinside_log_err("Save accesskey_secert error.");
            payload[0] = 0xFF;
            goto protocol_exit;
        }
    }

    _need_write = default_write;
    memset(tmp, 0x00, TMP_STR_SIZE_MAX);
    if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_VENDORID, tmp, TMP_STR_SIZE_MAX) == JOYINSIDE_OK) {
        if ((strlen(tmp) == vendor_id_len) && (strcmp(tmp, vendor_id) == 0)) {
            _need_write = 0;
        }
    }
    if (_need_write) {
        change = 1;
        if (set_info_by_key(JOYINSIDE_KV_JOYINSIDE_VENDORID, vendor_id, vendor_id_len) != JOYINSIDE_OK) {
            joyinside_log_err("Save vendor_id error.");
            payload[0] = 0xFF;
            goto protocol_exit;
        }
    }

    _need_write = default_write;
    uint8_t old_version = 0;
    if (get_info_by_key(JOYINSIDE_KV_DEV_FEATURE_VERSION, (char *)&old_version, sizeof(old_version)) == JOYINSIDE_OK) {
        if (old_version == feature_version) {
            _need_write = 0;
        }
    }
    if (_need_write) {
        change = 1;
        if (set_info_by_key(JOYINSIDE_KV_DEV_FEATURE_VERSION, 
                (char *)&feature_version, sizeof(feature_version)) != JOYINSIDE_OK) {
            joyinside_log_err("Save feature_version error.");
            payload[0] = 0xFF;
            goto protocol_exit;
        }
    }
    
    _need_write = default_write;
    uint16_t old_model_id = 0;
    if (get_info_by_key(JOYINSIDE_KV_DEV_MODEL_ID, (char *)&old_model_id, sizeof(old_model_id)) == JOYINSIDE_OK) {
        if (old_model_id == model_id) {
            _need_write = 0;
        }
    }
    if (_need_write) {
        change = 1;
        if (set_info_by_key(JOYINSIDE_KV_DEV_MODEL_ID, 
                (char *)&model_id, sizeof(model_id)) != JOYINSIDE_OK) {
            joyinside_log_err("Save model_id error.");
            payload[0] = 0xFF;
            goto protocol_exit;
        }
    }
#endif

protocol_exit:

    if (change) {
        joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK);
    }

    if (payload[0] == 0xFF) {
        joyinside_kv_del(JOYINSIDE_KV_DEV_MODEL_ID);
        joyinside_kv_del(JOYINSIDE_KV_DEV_FEATURE_VERSION);
        joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_VENDORID);
        joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT);
        joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID);
        joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_APPID);
        joyinside_kv_del(JOYINSIDE_KV_DEV_PID);
    }
    

    uart_protocol_raw_send(PROTOCOL_CMD_SET_MODEL_PID_RSP, payload, 1);

    if (tmp) {
        heap_caps_free(tmp);
    }

    return;
}
void protocol_restart(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0x00};
    uart_protocol_raw_send(PROTOCOL_CMD_RESTART_RSP, payload, 1);

    joyinside_set_event(JOYINSIDE_EVENT_REBOOT);
}

void protocol_factory_reset(uint8_t *data, uint16_t len, void *user_data)
{
    // factory_reset
    int ret = joyinside_set_event(JOYINSIDE_EVENT_RESET);
    uint8_t payload[1] = {0x00};
    if (ret == 0) {
        payload[0] = 0x00;
    } else {
        payload[0] = 0xff;
    }
    uart_protocol_raw_send(PROTOCOL_CMD_FACTORY_RESET_RSP, payload, 1);
}

void protocol_audio_params(uint8_t *data, uint16_t len, void *user_data)
{
    int offset = 0, i;
    int32_t i_gain = (int32_t)(READ_I32_BE(data+offset)); offset += 4;
    if (i_gain != 0) {
        float mic_gain = i_gain / 100.0;
        board_input_set_gain(mic_gain);
        set_info_by_key(JOYINSIDE_KV_DEV_MIC_GAIN, (char *)&mic_gain, sizeof(mic_gain));
    }

    int32_t aec_params = (int32_t)(READ_I32_BE(data+offset)); offset += 4;
    prox_wakeup_rms_params params = {0x00};
    params.fcun_type = data[offset]; offset += 1;;
    params.param1 = (int32_t)(READ_I32_BE(data+offset)); offset += 4;
    params.param2 = (int32_t)(READ_I32_BE(data+offset)); offset += 4;
    params.param3 = (int32_t)(READ_I32_BE(data+offset)); offset += 4;
    prox_wakeup_mic_set_rms_params(&params);

    int8_t speaker_type = data[offset]; offset += 1;
    if (offset < len) {
    #define VOLMAP_LEVEL 11
        volume_map_params_t vm_p = {0x00};
        vm_p.type = speaker_type;
        if ( speaker_type == VOLUME_MAP_TYPE_CUSTOM ) {
            for (i = 0; i < VOLMAP_LEVEL && offset < len; i++) {
                vm_p.custome_db_value[i]  = (int32_t)(READ_U32_BE(data+offset)); offset += 4;
            } 
        } else if ( speaker_type == VOLUME_MAP_TYPE_LOGARITHMIC_FUNCTION ) {
            vm_p.logarithmic.max = (int32_t)(READ_U32_BE(data+offset)); offset += 4;
            vm_p.logarithmic.min = (int32_t)(READ_U32_BE(data+offset)); offset += 4;
            vm_p.logarithmic.k = (int32_t)(READ_U32_BE(data+offset)); offset += 4;
        }
        volume_map_params_t g_vm = {0x00};
        get_info_by_key(JOYINSIDE_KV_DEV_VOLUME_MAPS, (char *)&g_vm, sizeof(volume_map_params_t));
        if (memcmp(&g_vm, &vm_p, sizeof(volume_map_params_t)) != 0) {
            board_output_set_volume_map(&vm_p);
            set_info_by_key(JOYINSIDE_KV_DEV_VOLUME_MAPS, (char *)(&vm_p), sizeof(volume_map_params_t));
        }
    }

    uint8_t payload[1] = {0x00};
    uart_protocol_raw_send(PROTOCOL_CMD_AUDIO_PARAMS_RSP, payload, 1);
}

void protocol_module_run_mode(uint8_t *data, uint16_t len, void *user_data)
{
    if (!data || len != 1) {
        return;
    }
    uint8_t payload[1] = {0x00};
    int runmode = data[0];
    if (set_info_by_key(JOYINSIDE_KV_DEV_RUN_MODE, (char *)&runmode, sizeof(runmode)) != ESP_OK) {
        payload[0] = 255;
    }
    uart_protocol_raw_send(PROTOCOL_CMD_MODULE_RUN_MODE_RSP, payload, 1);

    if (payload[0] == 0) {
        joyinside_log_info("Start to change the module run mode: %d", runmode);
        joyinside_set_event(JOYINSIDE_EVENT_REBOOT);
    }
}

void protocol_read_local_volume(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0x00}; // 获取音量
    int vol = 80;
    //esp_audio_get_play_vol(&vol);
    board_get_output_volume(&vol);
    payload[0] = (uint8_t)vol;
    uart_protocol_raw_send(PROTOCOL_CMD_VOLUME_GET_RSP, payload, 1);
}

void protocol_write_local_volume(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0x00};
    if ( !data || len <=0 ) {
        payload[0] = 1;
    } else {
        int o_vol = 0;
        board_get_output_volume(&o_vol);
        int n_vol = (int)data[0];
        if (o_vol != n_vol) {
            joyinside_set_vol(n_vol);
            int pc = 1, piids[1] = {SRV_SPEAKER_PROP_VOLUME_ID};
            service_speaker_change(pc, piids);
        }
    }
    uart_protocol_raw_send(PROTOCOL_CMD_VOLUME_SET_RSP, payload, 1);

}

/*
当前音色
*/
void protocol_read_local_tone(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t tone[32] = {0};


    uart_protocol_raw_send(PROTOCOL_CMD_TONE_GET_RSP, tone, 32);
}

void protocol_write_local_tone(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0x00};

    uint16_t offset = 0;
    uint8_t voice_speed = data[offset++];
    uint8_t voice_volume = data[offset++];
    uint8_t role_code_len = data[offset++];
    if (role_code_len > 0) {
        char *role_code = heap_caps_malloc(role_code_len, MALLOC_CAP_SPIRAM);
        if (!role_code) {
            joyinside_log_err("OOM at alloc role code string");
            payload[0] = 0xFF;
            goto protocol_write_local_tone_exit;
        }
        memset(role_code, 0x00, role_code_len);
        memcpy(role_code, &data[offset], role_code_len);
        offset += role_code_len;
        free(role_code);
    }

protocol_write_local_tone_exit:
    uart_protocol_raw_send(PROTOCOL_CMD_TONE_SET_RSP, payload, 1);
    return;
}

void protocol_read_local_dialogue(uint8_t *data, uint16_t len, void *user_data)
{
    // 获取状态
    uint8_t payload[1] = {0x00};
    payload[0] = chat_status_get()?1:0;

    uart_protocol_raw_send(PROTOCOL_CMD_DIALOGUE_STATUS_RSP, payload, 1);
}
void protocol_inter_local_dialogue(uint8_t *data, uint16_t len, void *user_data)
{
    /* 打断当前语言对话 */
    joyinside_cloud_chat_interrupt();

    uart_protocol_raw_send(PROTOCOL_CMD_AUDIO_INTERUPTION_RSP, NULL, 0);
}

extern void protocol_prop_change_speaker_enable(int enable);

void protocol_audio_enable(uint8_t *data, uint16_t len, void *user_data)
{
    bool enable = data[0]?true:false;
    joyinside_log_debug(">>>>>>>>>>> audio enable: %d", enable);
    uart_protocol_raw_send(PROTOCOL_CMD_AUDIO_MIC_ENABLE_RSP, NULL, 0);

    if (enable == audio_enable_get()) {
        return;
    }
    audio_enable_set(enable);
    //protocol_prop_change_speaker_enable(enable);
    //protocol_write_audio_enable_notify(enable);
    int pc = 1;
    int piids[1] = {SRV_SPEAKER_PROP_AUDIO_ENABLE_ID};
    service_speaker_change(pc, piids);
}

extern void audio_chat_exit(int);

void protocol_audio_stop(uint8_t *data, uint16_t len, void *user_data)
{
    joyinside_log_debug(">>>>>>>>>>> audio stop.");
    int notify_num = 0;
    if (len > 0) {
        notify_num = (int)data[0];
    }
    if (chat_status_get()) {
#ifndef CONFIG_VENDOR_MEILING
        audio_chat_exit(notify_num);
#endif

    }
    uart_protocol_raw_send(PROTOCOL_CMD_AUDIO_STOP_RSP, NULL, 0);
}

void protocol_audio_tts_enable(uint8_t *data, uint16_t len, void *user_data)
{
    audio_tts_enable_set(data[0]?true:false);
    joyinside_log_info("Voice audio text enalbe is %s", data[0]?"true":"false");
    uart_protocol_raw_send(PROTOCOL_CMD_AUDIO_TTS_ENABLE_RSP, NULL, 0);
}

/**
 * @brief downstream
 * 
 */
void protocol_write_time(uint8_t *data, uint16_t len, void *user_data)
{
    time_t now;
    time(&now);
    uint8_t payload[TIME_SIZE_MAX] = {0};
    int offset = 0;
    PAYLOAD_SET_UINT32(payload, offset, (uint32_t)now);

    uart_protocol_send(PROTOCOL_CMD_TIME_SYNC, PROTOCOL_CMD_TIME_SYNC_RSP, payload, offset, UART_PROTOCOL_DELAY_TIME, NULL, NULL);
    //uart_protocol_raw_send(PROTOCOL_CMD_TIME_SYNC, payload, offset);
}
void protocol_write_model_status(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0};
    payload[0] = system_status_get();
    uart_protocol_send(PROTOCOL_CMD_MODEL_STATUS_CHANGE, PROTOCOL_CMD_MODEL_STATUS_CHANGE_RSP, payload, 1, UART_PROTOCOL_DELAY_TIME, NULL, NULL);
    //uart_protocol_raw_send(PROTOCOL_CMD_MODEL_STATUS_CHANGE, payload, 1);
}

void protocol_reset_notify()
{
    //uart_protocol_raw_send(PROTOCOL_CMD_RESET_NOTIFY_REQ, NULL, 0);
    uart_protocol_send(PROTOCOL_CMD_RESET_NOTIFY_REQ, PROTOCOL_CMD_RESET_NOTIFY_RSP, NULL, 0, UART_PROTOCOL_DELAY_TIME, NULL, NULL);
}

void protocol_write_talk_status(uart_chat_status_t status)
{
    uint8_t payload[1] = {0};
    payload[0] = status;
    uart_protocol_send(PROTOCOL_CMD_WRITE_DIALOGUE_STATUS, PROTOCOL_CMD_WRITE_DIALOGUE_STATUS_RSP, payload, 1, UART_PROTOCOL_DELAY_TIME, NULL, NULL);
    //uart_protocol_raw_send(PROTOCOL_CMD_WRITE_DIALOGUE_STATUS, payload, 1);
}

void protocol_write_wakeup_status()
{
    uart_protocol_send(PROTOCOL_CMD_WAKEUP_REQ, PROTOCOL_CMD_WAKEUP_RSP, NULL, 0, UART_PROTOCOL_DELAY_TIME, NULL, NULL);
}

void protocol_write_ping(uint8_t *data, uint16_t len, void *user_data)
{
    // uart_protocol_send(PROTOCOL_CMD_KEEPALIVE, PROTOCOL_CMD_KEEPALIVE_RSP, NULL, 0, 0, NULL, NULL);
    uart_protocol_raw_limit_send(PROTOCOL_CMD_KEEPALIVE, NULL, 0, 0);
}

void protocol_write_timer_switch(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload = data[0];
    
    // uart_protocol_raw_send(PROTOCOL_CMD_TIMER_SWITCH, &payload, sizeof(payload));
    uart_protocol_send(PROTOCOL_CMD_TIMER_SWITCH, PROTOCOL_CMD_TIMER_SWITCH_RSP, &payload, sizeof(payload), UART_PROTOCOL_DELAY_TIME, NULL, NULL);
}

void protocol_write_dialogue(uint8_t *data, uint16_t len, void *user_data)
{
    joyinside_log_debug(">>>>>>>>>> write dialogue status.");
    uart_protocol_send(PROTOCOL_CMD_WRITE_DIALOGUE_STATUS, PROTOCOL_CMD_WRITE_DIALOGUE_STATUS_RSP, data, len, 0, NULL, NULL);
}

void protocol_write_audio_enable_notify(bool enable)
{
    uint8_t payload[1] = {0x00};
    payload[0] = enable?1:0;
    uart_protocol_send(PROTOCOL_CMD_AUDIO_ENABLE_NOTIFY_REQ, PROTOCOL_CMD_AUDIO_ENABLE_NOTIFY_RES, payload, 1, 0, NULL, NULL);
}

void protocol_write_vol_change_notify()
{
    int vol = 80;
    //esp_audio_get_play_vol(&vol);
    board_get_output_volume(&vol);
    uint8_t payload[1] = {0x00};
    payload[0] = vol;
    uart_protocol_send(PROTOCOL_CMD_VOL_CHANGE_NOTIFY_REQ, PROTOCOL_CMD_VOL_CHANGE_NOTIFY_RSP, payload, 1, 0, NULL, NULL);
}


void protocol_write_tts_sentence(uint8_t *data, uint16_t len, void *user_data)
{
    if (!audio_tts_enable_get()) {
        return;
    }
    int i = 0, slen = 0;
    for (i = 0; i <= (len/PROTOCOL_PAYLOAD_MAX_SIZE); i++) {
        slen = len-(i*PROTOCOL_PAYLOAD_MAX_SIZE);
        slen = (slen > PROTOCOL_PAYLOAD_MAX_SIZE)?PROTOCOL_PAYLOAD_MAX_SIZE:slen;
        uart_protocol_send(PROTOCOL_CMD_TTS_SENTENCE, PROTOCOL_CMD_TTS_SENTENCE_RSP, 
                data+(i*PROTOCOL_PAYLOAD_MAX_SIZE), slen, 1000, NULL, NULL);
    }
}

void protocol_write_asr_text(uint8_t *data, uint16_t len, void *user_data)
{
    if (!audio_tts_enable_get()) {
        return;
    }
    int i = 0, slen = 0;
    for (i = 0; i <= (len/PROTOCOL_PAYLOAD_MAX_SIZE); i++) {
        slen = len-(i*PROTOCOL_PAYLOAD_MAX_SIZE);
        slen = (slen > PROTOCOL_PAYLOAD_MAX_SIZE)?PROTOCOL_PAYLOAD_MAX_SIZE:slen;
        uart_protocol_send(PROTOCOL_CMD_ASR_TEXT_REQ, PROTOCOL_CMD_ASR_TEXT_RSP, 
                data+(i*PROTOCOL_PAYLOAD_MAX_SIZE), slen, 1000, NULL, NULL);
    }
}

void protocol_write_emotion_text(uint8_t *data, uint16_t len, void *user_data)
{
    uart_protocol_send(PROTOCOL_CMD_CHAT_EMOTION_REQ, PROTOCOL_CMD_CHAT_EMOTION_RSP, 
                data, len, 1000, NULL, NULL);
}

void protocol_text_to_speech(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0x00};
    if (chat_status_get()) {
        audio_chat_exit(-1);
    }

    if (!joyinside_cloud_is_connected()) {
        joyinside_cloud_connect();
    }

    char *str = malloc(len+1);
    if (!str) {
        joyinside_log_err("OOM at alloc text to speech.");
        return;
    }
    memcpy(str, data, len);
    str[len] = '\0';
    
    if (joyinside_cloud_text_to_speech(str) != 0) {
        payload[0] = 1;
    }
    free(str);
    uart_protocol_raw_send(PROTOCOL_CMD_TEXT2SPEECH_RSP, payload, 1);
}

void protocol_chat_text(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0x00};
    if (chat_status_get()) {
        audio_chat_exit(-1);
    } 

    char *str = malloc(len+1);
    if (str) {
        memcpy(str, data, len);
        str[len] = '\0';
        if (joyinside_cloud_text_input(str) != 0) {
            payload[0] = 1;
        }
        free(str);
    } else {
        joyinside_log_err("OOM at in the protocol chat exit.");
        payload[0] = 255;
    }
    
    uart_protocol_raw_send(PROTOCOL_CMD_CHAT_TEXT_RSP, payload, 1);
}

void protocol_speaker_pa_enable(uint8_t *data, uint16_t len, void *user_data)
{
    if (len != 1) {
        return;
    }
    board_enable_output((data[0]==0)?false:true);

    uint8_t payload[1] = {0x00};
    payload[0] = board_output_is_enable()?1:0;

    uart_protocol_raw_send(PROTOCOL_CMD_SPEAKER_PA_ENABLE_RSP, payload, 1);
}


#define READ_OTA_START_SUCEESS      (0x01)
#define READ_OTA_START_FAIL         (0x00)
#define VERSION_LEN_MAX             (32)
#define CRC32_SIZE                  (4)
#define MD5_SIZE                    (16)

void protocol_read_ota_start(uint8_t *data, uint16_t len, void *user_data)
{
    int ret = -1;
    uint8_t payload[PROTOCOL_PAYLOAD_MAX_SIZE] = {0};
    uint16_t send_offset = 0;

    uint8_t version_len = 0;
    version_len = data[0];
    char version[XMODEM_OTA_VERSION_MAX_LEN] = {0};
    memset(version, 0x00, XMODEM_OTA_VERSION_MAX_LEN);
    memcpy(version, &data[1], version_len<XMODEM_OTA_VERSION_MAX_LEN?version_len:XMODEM_OTA_VERSION_MAX_LEN-1);
    
    xiot_ota_param_t *param = heap_caps_malloc(sizeof(xiot_ota_param_t), MALLOC_CAP_SPIRAM);
    if (!param) {
        joyinside_log_err("OOM at alloc params in read ota start.");
        payload[0] = READ_OTA_START_FAIL;
        send_offset = 1;
        goto protocol_read_ota_start_exit;
    }
    memset(param, 0x00, sizeof(xiot_ota_param_t));
    if (get_info_by_key(JOYINSIDE_KV_MCU_OTA_PARAMS, (char *)param, sizeof(xiot_ota_param_t)) != JOYINSIDE_ERR_OK) {
        joyinside_log_err("get ota param fail");
        payload[0] = READ_OTA_START_FAIL;
        send_offset = 1;
        goto protocol_read_ota_start_exit;
    }

    if (param->fireware_size < 1000 * 1000) {
        if (joyinside_calculate_file_crc32(param->fireware_path, param->fireware_size, &param->crc32) != 0){
            payload[0] = READ_OTA_START_FAIL;
            send_offset = 1;
            goto protocol_read_ota_start_exit;
        }
    }

    payload[send_offset++] = READ_OTA_START_SUCEESS;
    PAYLOAD_SET_UINT32(payload, send_offset, param->fireware_size);

    payload[send_offset++] = strlen(param->version);
    memcpy(&payload[send_offset], param->version, strlen(param->version));
    send_offset += strlen(param->version);

    PAYLOAD_SET_UINT32(payload, send_offset, param->crc32);
    memcpy(&payload[send_offset], param->md5, XMODEM_OTA_MD5_MAX_LEN);
    send_offset += XMODEM_OTA_MD5_MAX_LEN;

    joyinside_log_info("ota start success, fireware size: %d, crc32: %u, md5: %s", param->fireware_size, param->crc32, param->md5);
    ota_active_type_set(OTA_TYPE_MCU);
    if (param->fireware_size >= 1000 * 1000) {
        if (uart_enter_xmodem_1k_mode(param->url, param->md5) != 0) {
            joyinside_log_err("enter xmodem mode fail");
            payload[0] = READ_OTA_START_FAIL;
            send_offset = 1;
            goto protocol_read_ota_start_exit;
        }
    } else {
        if (uart_enter_xmodem_mode(param->fireware_path, param->fireware_size) != JOYINSIDE_ERR_OK) {
            joyinside_log_err("enter xmodem mode fail");
            payload[0] = READ_OTA_START_FAIL;
            send_offset = 1;
            goto protocol_read_ota_start_exit;
        }
    }

protocol_read_ota_start_exit:

    if (param) {
        free(param);
    }
    uart_protocol_xmodem_send(PROTOCOL_CMD_READ_OTA_START_RSP, payload, send_offset);
}

typedef void (*protocol_callback_t)(uint8_t *data, uint16_t len, void *user_data);

typedef struct {
    uint16_t action_id_req;
    uint16_t action_id_res;
    protocol_callback_t protocol_req;
    protocol_callback_t protocol_res;
} protocol_msg_process_t;

const static  protocol_msg_process_t protocol_msg_process_table[] = {
    {PROTOCOL_CMD_RAED_MAC_REQ,             PROTOCOL_CMD_RAED_MAC_RSP,              NULL,                       protocol_read_mac               },
    {PROTOCOL_CMD_READ_TIME_REQ,            PROTOCOL_CMD_READ_TIME_RSP,             NULL,                       protocol_read_time              },
    {PROTOCOL_CMD_READ_VERSION_REQ,         PROTOCOL_CMD_READ_VERSION_RSP,          NULL,                       protocol_read_version           },
    {PROTOCOL_CMD_MODEL_STATUS_REQ,         PROTOCOL_CMD_MODEL_STATUS_RSP,          NULL,                       protocol_read_wifi_status       },
    {PROTOCOL_CMD_MODEL_PID_REQ,            PROTOCOL_CMD_MODEL_PID_RSP,             NULL,                       protocol_read_pid               },
    {PROTOCOL_CMD_NET_STATUS_REQ,           PROTOCOL_CMD_NET_STATUS_RSP,            NULL,                       protocol_net_status_req         },
    {PROTOCOL_CMD_SET_MODEL_PID_REQ,        PROTOCOL_CMD_SET_MODEL_PID_RSP,         NULL,                       protocol_write_pid              },
    {PROTOCOL_CMD_RESTART_REQ,              PROTOCOL_CMD_RESTART_RSP,               NULL,                       protocol_restart                },
    {PROTOCOL_CMD_FACTORY_RESET_REQ,        PROTOCOL_CMD_FACTORY_RESET_RSP,         NULL,                       protocol_factory_reset          },
    {PROTOCOL_CMD_AUDIO_PARAMS_REQ,         PROTOCOL_CMD_AUDIO_PARAMS_RSP,          NULL,                       protocol_audio_params           },
    {PROTOCOL_CMD_MODULE_RUN_MODE_REQ,      PROTOCOL_CMD_MODULE_RUN_MODE_RSP,       NULL,                       protocol_module_run_mode        },
    {PROTOCOL_CMD_PROP_CHANGE_REPORT,       PROTOCOL_CMD_PROP_CHANGE_REPORT_RSP,    NULL,                       protocol_prop_change            },
    {PROTOCOL_CMD_EVENT_TRIGGER_REPORT,     PROTOCOL_CMD_EVENT_TRIGGER_REPORT_RSP,  NULL,                       protocol_event_notify           },
    {PROTOCOL_CMD_PROP_NOTIFY_REPORT,       PROTOCOL_CMD_PROP_NOTIFY_REPORT_RSP,    NULL,                       protocol_prop_notify            },
    {PROTOCOL_CMD_VOLUME_GET_REQ,           PROTOCOL_CMD_VOLUME_GET_RSP,            NULL,                       protocol_read_local_volume      },
    {PROTOCOL_CMD_VOLUME_SET_REQ,           PROTOCOL_CMD_VOLUME_SET_RSP,            NULL,                       protocol_write_local_volume     },
    {PROTOCOL_CMD_TONE_GET_REQ,             PROTOCOL_CMD_TONE_GET_RSP,              NULL,                       protocol_read_local_tone        },
    {PROTOCOL_CMD_TONE_SET_REQ,             PROTOCOL_CMD_TONE_SET_RSP,              NULL,                       protocol_write_local_tone       },
    {PROTOCOL_CMD_DIALOGUE_STATUS_REQ,      PROTOCOL_CMD_DIALOGUE_STATUS_RSP,       NULL,                       protocol_read_local_dialogue    },
    {PROTOCOL_CMD_AUDIO_INTERUPTION_REQ,    PROTOCOL_CMD_AUDIO_INTERUPTION_RSP,     NULL,                       protocol_inter_local_dialogue   },
    
    {PROTOCOL_CMD_AUDIO_MIC_ENABLE_REQ,     PROTOCOL_CMD_AUDIO_MIC_ENABLE_RSP,      NULL,                       protocol_audio_enable           },
    {PROTOCOL_CMD_AUDIO_STOP_REQ,           PROTOCOL_CMD_AUDIO_STOP_RSP,            NULL,                       protocol_audio_stop             },
    {PROTOCOL_CMD_AUDIO_TTS_ENABLE_REQ,     PROTOCOL_CMD_AUDIO_TTS_ENABLE_RSP,      NULL,                       protocol_audio_tts_enable       },

    // 声纹管理（模组本地处理，不经 MCU 透传）
    {PROTOCOL_CMD_VOICEPRINT_QUERY_REQ,     PROTOCOL_CMD_VOICEPRINT_QUERY_RSP,      NULL,                       vp_mcu_query                    },
    {PROTOCOL_CMD_VOICEPRINT_DELETE_REQ,    PROTOCOL_CMD_VOICEPRINT_DELETE_RSP,     NULL,                       vp_mcu_delete                   },
    {PROTOCOL_CMD_VOICEPRINT_RENAME_REQ,    PROTOCOL_CMD_VOICEPRINT_RENAME_RSP,     NULL,                       vp_mcu_rename                   },

    {PROTOCOL_CMD_TIME_SYNC,                PROTOCOL_CMD_TIME_SYNC_RSP,             protocol_write_time,        NULL                            },
    {PROTOCOL_CMD_MODEL_STATUS_CHANGE,      PROTOCOL_CMD_MODEL_STATUS_CHANGE_RSP,   protocol_write_model_status,NULL                            },
    {PROTOCOL_CMD_KEEPALIVE,                PROTOCOL_CMD_KEEPALIVE_RSP,             protocol_write_ping,        NULL                            },
    {PROTOCOL_CMD_TIMER_SWITCH,             PROTOCOL_CMD_TIMER_SWITCH_RSP,          protocol_write_timer_switch,NULL                            },
    {PROTOCOL_CMD_PROP_READ,                PROTOCOL_CMD_PROP_READ_RSP,             NULL,                       protocol_prop_read_rsp_cb       },
    {PROTOCOL_CMD_METHOD_WEITE,             PROTOCOL_CMD_METHOD_WRITE_RSP,          NULL,                       protocol_prop_write_rsp_cb      },
    {PROTOCOL_CMD_METHOD_INVOKE_ACTION,     PROTOCOL_CMD_METHOD_INVOKE_ACTION_RSP,  NULL,                       protocol_invoke_action_rsp_cb   },
    {PROTOCOL_CMD_REQ_PROP_NOTIFY_ALL,      PROTOCOL_CMD_REQ_PROP_NOTIFY_ALL_RSP,   NULL,                       protocol_req_notify_all_resp_cb },
    {PROTOCOL_CMD_WRITE_DIALOGUE_STATUS,    PROTOCOL_CMD_WRITE_DIALOGUE_STATUS_RSP, protocol_write_dialogue,    NULL                            },
    {PROTOCOL_CMD_TTS_SENTENCE,             PROTOCOL_CMD_TTS_SENTENCE_RSP,          protocol_write_tts_sentence,NULL                            },
    {PROTOCOL_CMD_TEXT2SPEECH_REQ,          PROTOCOL_CMD_TEXT2SPEECH_RSP,           NULL,                       protocol_text_to_speech         },
    {PROTOCOL_CMD_CHAT_TEXT_REQ,            PROTOCOL_CMD_CHAT_TEXT_RSP,             NULL,                       protocol_chat_text              },
    {PROTOCOL_CMD_SPEAKER_PA_ENABLE_REQ,    PROTOCOL_CMD_SPEAKER_PA_ENABLE_RSP,     NULL,                       protocol_speaker_pa_enable      },
    {PROTOCOL_CMD_WRITE_OTA_START,          PROTOCOL_CMD_WRITE_OTA_START_RSP,       NULL,                       NULL                            },
    {PROTOCOL_CMD_READ_OTA_START,           PROTOCOL_CMD_READ_OTA_START_RSP,        NULL,                       protocol_read_ota_start         },

    // Factory mode protocol
    {PROTOCOL_CMD_FACTORY_TEST_START_REQ,   PROTOCOL_CMD_FACTORY_TEST_START_RSP,    NULL,                       uart_factory_initialize         },
    {PROTOCOL_CMD_FACTORY_WRITE_WIFI_INFO,  PROTOCOL_CMD_FACTORY_WRITE_WIFI_INFO_RSP, NULL,                     uart_factory_wifi_info          },
    {PROTOCOL_CMD_FACTORY_READ_VERSION,     PROTOCOL_CMD_FACTORY_READ_VERSION_RSP,  NULL,                       uart_read_version               },
    {PROTOCOL_CMD_FACTORY_READ_WIFI_STATUS, PROTOCOL_CMD_FACTORY_READ_WIFI_STATUS_RSP, NULL,                    uart_read_wifi_status           },
    {PROTOCOL_CMD_FACTORY_RAPID_TEST_CMD,   PROTOCOL_CMD_FACTORY_RAPID_TEST_CMD_RSP,NULL,                       uart_factory_rapid_test_cmd     },
};


void protocol_async_process(uint16_t action_id, uint8_t *payload, uint16_t payload_len, void *user_data)
{
    joyinside_log_debug("protocol_async_process action_id: %d, payload_len: %d", action_id, payload_len);
    int process_table_size = sizeof(protocol_msg_process_table) / sizeof(protocol_msg_process_t);
    for (int i = 0; i < process_table_size; i++) {
        if (action_id == protocol_msg_process_table[i].action_id_req) {
            if (protocol_msg_process_table[i].protocol_res)
                protocol_msg_process_table[i].protocol_res(payload, payload_len, user_data);
        }
    }
}

void protocol_request(uint16_t action_id, uint8_t *payload, uint16_t payload_len, void *user_data)
{
    joyinside_log_debug("protocol_request action_id: %d, payload_len: %d", action_id, payload_len);
    int process_table_size = sizeof(protocol_msg_process_table) / sizeof(protocol_msg_process_t);
    for (int i = 0; i < process_table_size; i++) {
        if (action_id == protocol_msg_process_table[i].action_id_req) {
            if (protocol_msg_process_table[i].protocol_req)
                protocol_msg_process_table[i].protocol_req(payload, payload_len, user_data);
        }
    }
}
