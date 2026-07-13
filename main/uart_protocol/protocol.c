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

#include "ws_connect.h"

#include "joyinside_event.h"
#include "state.h"
#include "xmodem_ota.h"
#include "uart_factory.h"
#include "cias_ota.h"
#include "ota.h"
#include "mbedtls/md5.h"

#define UART_PROTOCOL_DELAY_TIME        (1000)

extern bool get_chat_status();
extern void set_chat_status(bool);
extern void set_chat_timer(bool);
extern void reset_chat_timer();
extern void set_chat_exit_voice_num(int);

/**
 * @brief upstream 
 * 
 */

#include "esp_mac.h"
void protocol_read_mac(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_BT));
    char payload[18] = {0};
    int actual_len = snprintf(payload, sizeof(payload), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    uart_protocol_raw_send(PROTOCOL_CMD_RAED_MAC_RSP, (uint8_t *)payload, actual_len);
}
#include <time.h>
#include "sys/time.h"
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
#include "version.h"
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
    payload[0] = (uint8_t)get_system_status();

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

#define OFFSET_CHECK(offset, len) \
    do { \
        if (offset > len) { \
            payload[0] = 0xFF; \
            goto protocol_write_pid_exit; \
        } \
    } while(0)

void protocol_write_pid(uint8_t *data, uint16_t len, void *user_data)
{
    char *tmp = NULL;
    uint8_t payload[1] = {0x00};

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
        goto protocol_write_pid_exit;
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

    uint8_t feature_vesrion = data[offset++];

    uint16_t model_id = READ_U16_BE(&data[offset]);
    offset += 2;
    OFFSET_CHECK(offset, len);

    int ret = JOYINSIDE_OK;

    joyinside_log_debug("Set info\n\tpid: %d, appid: %d, feature_version: %d", pid, appid, feature_vesrion);
    joyinside_log_debug("\taccesskey_id(%d): %s\n", accesskey_id_len, accesskey_id);
    joyinside_log_debug("\taccesskey_secert(%d): %s\n", accesskey_secert_len, accesskey_secert);
    joyinside_log_debug("\tvendorid(%d): %s\n", vendor_id_len, vendor_id);
    joyinside_log_debug("\tfeture_version: %d", feature_vesrion);
    joyinside_log_debug("\tmodel_id: %d", model_id);

    int _pid = 0, _need_write = 1;
    ret = get_info_by_key(JOYINSIDE_KV_DEV_PID, (char *)&_pid, sizeof(_pid));
    if ( ret == JOYINSIDE_OK && _pid == pid ) {
        _need_write = 0;
    }
    if (_need_write ) {
        if (set_info_by_key(JOYINSIDE_KV_DEV_PID, (char *)&pid, sizeof(pid)) != JOYINSIDE_ERR_OK) {
            joyinside_log_err("Save pid error.");
            payload[0] = 0xFF;
            goto protocol_write_pid_exit;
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
        memset(tmp, 0x00, TMP_STR_SIZE_MAX);
        snprintf(tmp, TMP_STR_SIZE_MAX, "%d", (int)appid);
        if (set_info_by_key(JOYINSIDE_KV_JOYINSIDE_APPID, tmp, strlen(tmp)) != JOYINSIDE_OK) {
            joyinside_log_err("Save appid error.");
            payload[0] = 0xFF;
            goto protocol_write_pid_exit;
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
        if (set_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID, accesskey_id, accesskey_id_len) != JOYINSIDE_OK) {
            joyinside_log_err("Save accesskey_id error.");
            payload[0] = 0xFF;
            goto protocol_write_pid_exit;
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
        if (set_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT, accesskey_secert, accesskey_secert_len) != JOYINSIDE_OK) {
            joyinside_log_err("Save accesskey_secert error.");
            payload[0] = 0xFF;
            goto protocol_write_pid_exit;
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
        if (set_info_by_key(JOYINSIDE_KV_JOYINSIDE_VENDORID, vendor_id, vendor_id_len) != JOYINSIDE_OK) {
            joyinside_log_err("Save vendor_id error.");
            payload[0] = 0xFF;
            goto protocol_write_pid_exit;
        }
    }

    _need_write = default_write;
    uint8_t old_version = 0;
    if (get_info_by_key(JOYINSIDE_KV_DEV_FEATURE_VERSION, (char *)&old_version, sizeof(old_version)) == JOYINSIDE_OK) {
        if (old_version == feature_vesrion) {
            _need_write = 0;
        }
    }
    if (_need_write) {
        if (set_info_by_key(JOYINSIDE_KV_DEV_FEATURE_VERSION, 
                (char *)&feature_vesrion, sizeof(feature_vesrion)) != JOYINSIDE_OK) {
            joyinside_log_err("Save feature_vesrion error.");
            payload[0] = 0xFF;
            goto protocol_write_pid_exit;
        }
    }
    
    _need_write = default_write;
    uint16_t old_model_id = 0;
    if (get_info_by_key(JOYINSIDE_KV_DEV_FEATURE_VERSION, (char *)&old_model_id, sizeof(old_model_id)) == JOYINSIDE_OK) {
        if (old_model_id == model_id) {
            _need_write = 0;
        }
    }
    if (_need_write) {
        if (set_info_by_key(JOYINSIDE_KV_DEV_MODEL_ID, 
                (char *)&model_id, sizeof(model_id)) != JOYINSIDE_OK) {
            joyinside_log_err("Save model_id error.");
            payload[0] = 0xFF;
            goto protocol_write_pid_exit;
        }
    }

protocol_write_pid_exit:

    if (payload[0] == 0xFF) {
        joyinside_kv_del(JOYINSIDE_KV_DEV_MODEL_ID);
        joyinside_kv_del(JOYINSIDE_KV_DEV_FEATURE_VERSION);
        joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_VENDORID);
        joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT);
        joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID);
        joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_APPID);
        joyinside_kv_del(JOYINSIDE_KV_DEV_PID);
    }

    joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK);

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

extern void enter_deep_sleep(void);
#include "display_co5300.h"
void protocol_sleep(uint8_t *data, uint16_t len, void *user_data)
{
    // 参数: 0(或无参,兼容旧帧)=深睡; 1=熄屏(低功耗不深睡, 双击唤醒亮屏)
    uint8_t mode = (data && len >= 1) ? data[0] : 0;
    uint8_t payload[1] = {0x00};
    uart_protocol_raw_send(PROTOCOL_CMD_SLEEP_RSP, payload, 1);
    if (mode == 1) {
#ifdef CONFIG_JOYINSIDE_LCD_CO5300_ENABLE
        display_co5300_screen_off();   // 熄屏: 关屏+触摸双击手势, 双击自动亮屏(不重启)
#endif
    } else {
        enter_deep_sleep();            // 深睡: 双击唤醒=整机复位重启
    }
}
#include "cias_uart_codec.h"
void protocol_read_local_volume(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0x00};
    int vol = 80; // default volume
    get_info_by_key(JOYINSIDE_KV_DEV_VOL, (char *)&vol, sizeof(int));
    payload[0] = (uint8_t)vol;
    uart_protocol_raw_send(PROTOCOL_CMD_VOLUME_GET_RSP, payload, 1);
}

extern void protocol_prop_change_speaker_vol(int vol);
extern void joyinside_set_vol(int vol);   // 存KV(flash) + 下发US673, 掉电不丢
void protocol_write_local_volume(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0x00};
    if ( !data || len <=0 ) {
        payload[0] = 1;
    } else {
        uint8_t vol = data[0];
        joyinside_set_vol((int)vol);   // 原 cias_set_volume 不存flash, 改此接口持久化音量
        protocol_prop_change_speaker_vol((int)vol);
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
    char *role_code = heap_caps_malloc(role_code_len, MALLOC_CAP_SPIRAM);
    if (!role_code) {
        joyinside_log_err("OOM at alloc role code string");
        payload[0] = 0xFF;
        goto protocol_write_local_tone_exit;
    }
    memset(role_code, 0x00, role_code_len);
    memcpy(role_code, &data[offset], role_code_len);
    offset += role_code_len;

protocol_write_local_tone_exit:
    uart_protocol_raw_send(PROTOCOL_CMD_TONE_SET_RSP, payload, 1);

    return;
}

void protocol_read_local_dialogue(uint8_t *data, uint16_t len, void *user_data)
{
    // 获取状态
    uint8_t payload[1] = {0x00};
    payload[0] = get_chat_status()?1:0;

    uart_protocol_raw_send(PROTOCOL_CMD_DIALOGUE_STATUS_RSP, payload, 1);
}
void protocol_inter_local_dialogue(uint8_t *data, uint16_t len, void *user_data)
{
    /* 打断当前语言对话 */
    joyinside_cloud_chat_interrupt();

    uart_protocol_raw_send(PROTOCOL_CMD_AUDIO_INTERUPTION_RSP, NULL, 0);
}

extern void protocol_prop_change_speaker_enable(int enable);
extern void audio_enable(bool enable);
extern bool get_audio_enable();
void protocol_audio_enable(uint8_t *data, uint16_t len, void *user_data)
{
    bool enable = data[0]?true:false;
    joyinside_log_debug(">>>>>>>>>>> audio enable: %d", enable);
    uart_protocol_raw_send(PROTOCOL_CMD_AUDIO_MIC_ENABLE_RSP, NULL, 0);

    if (enable == get_audio_enable()) {
        return;
    }
    audio_enable(enable);
    protocol_prop_change_speaker_enable(enable);
    //protocol_write_audio_enable_notify(enable);
}

void protocol_audio_stop(uint8_t *data, uint16_t len, void *user_data)
{
    joyinside_log_debug(">>>>>>>>>>> audio stop.");
    if (get_chat_status()) {
#ifndef CONFIG_VENDOR_MEILING
        if (len > 0) {
            set_chat_exit_voice_num((int)data[0]);
        }
        set_chat_timer(false);
#endif
    }
    uart_protocol_raw_send(PROTOCOL_CMD_AUDIO_STOP_RSP, NULL, 0);
}
extern void audio_tts_enable(uint8_t enable);
void protocol_audio_tts_enable(uint8_t *data, uint16_t len, void *user_data)
{
    audio_tts_enable(data[0]);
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
    payload[0] = get_system_status();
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
    uart_protocol_send(PROTOCOL_CMD_WRITE_DIALOGUE_STATUS, PROTOCOL_CMD_WRITE_DIALOGUE_STATUS_RSP, payload, 1, PROTOCOL_CMD_RESET_NOTIFY_REQ, NULL, NULL);
    //uart_protocol_raw_send(PROTOCOL_CMD_WRITE_DIALOGUE_STATUS, payload, 1);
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

extern int get_audio_tts_enable();
void protocol_write_audio_enable_notify(bool enable)
{
    uint8_t payload[1] = {0x00};
    payload[0] = enable?1:0;
    uart_protocol_send(PROTOCOL_CMD_AUDIO_ENABLE_NOTIFY_REQ, PROTOCOL_CMD_AUDIO_ENABLE_NOTIFY_RES, payload, 1, 0, NULL, NULL);
}

void protocol_write_vol_change_notify()
{
    int vol = 80;
    get_info_by_key(JOYINSIDE_KV_DEV_VOL, (char *)&vol, sizeof(int));
    uint8_t payload[1] = {0x00};
    payload[0] = vol;
    uart_protocol_send(PROTOCOL_CMD_VOL_CHANGE_NOTIFY_REQ, PROTOCOL_CMD_VOL_CHANGE_NOTIFY_RSP, payload, 1, 0, NULL, NULL);
}


void protocol_write_tts_sentence(uint8_t *data, uint16_t len, void *user_data)
{
    if (!get_audio_tts_enable()) {
        return;
    }
    int i = 0, slen = 0;
    for (i = 0; i <= (len/PROTOCOL_PAYLOAD_MAX_SZIE); i++) {
        slen = len-(i*PROTOCOL_PAYLOAD_MAX_SZIE);
        slen = (slen > PROTOCOL_PAYLOAD_MAX_SZIE)?PROTOCOL_PAYLOAD_MAX_SZIE:slen;
        uart_protocol_send(PROTOCOL_CMD_TTS_SENTENCE, PROTOCOL_CMD_TTS_SENTENCE_RSP, 
                data+(i*PROTOCOL_PAYLOAD_MAX_SZIE), slen, 1000, NULL, NULL);
    }
}

void protocol_write_asr_text(uint8_t *data, uint16_t len, void *user_data)
{
    if (!get_audio_tts_enable()) {
        return;
    }
    int i = 0, slen = 0;
    for (i = 0; i <= (len/PROTOCOL_PAYLOAD_MAX_SZIE); i++) {
        slen = len-(i*PROTOCOL_PAYLOAD_MAX_SZIE);
        slen = (slen > PROTOCOL_PAYLOAD_MAX_SZIE)?PROTOCOL_PAYLOAD_MAX_SZIE:slen;
        uart_protocol_send(PROTOCOL_CMD_ASR_TEXT_REQ, PROTOCOL_CMD_ASR_TEXT_RSP, 
                data+(i*PROTOCOL_PAYLOAD_MAX_SZIE), slen, 1000, NULL, NULL);
    }
}

void protocol_text_to_speech(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0x00};
    if (get_chat_status()) {
        set_chat_status(false);
    }
    reset_chat_timer();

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


#define READ_OTA_START_SUCEESS      (0x01)
#define READ_OTA_START_FAIL         (0x00)
#define VERSION_LEN_MAX             (32)
#define CRC32_SIZE                  (4)
#define MD5_SIZE                    (16)

void protocol_read_ota_start(uint8_t *data, uint16_t len, void *user_data)
{
    int ret = -1;
    uint8_t payload[PROTOCOL_PAYLOAD_MAX_SZIE] = {0};
    uint16_t send_offset = 0;

    uint8_t version_len = 0;
    version_len = data[0];
    char version[XMODEM_OTA_VERSION_MAX_LEN] = {0};
    memset(version, 0x00, version_len);
    memcpy(version, &data[1], version_len - 1);

    
    xiot_ota_param_t *param = heap_caps_malloc(sizeof(xiot_ota_param_t), MALLOC_CAP_SPIRAM);
    memset(param, 0x00, sizeof(xiot_ota_param_t));
    if (get_info_by_key(JOYINSIDE_KV_MCU_OTA_PARAMS, (char *)param, sizeof(xiot_ota_param_t)) != JOYINSIDE_ERR_OK) {
        joyinside_log_err("get ota param fail");
        payload[0] = READ_OTA_START_FAIL;
        send_offset = 1;
        goto protocol_read_ota_start_exit;
    }

    if (joyinside_calculate_file_crc32(param->fireware_path, param->fireware_size, &param->crc32) != 0){
        payload[0] = READ_OTA_START_FAIL;
        send_offset = 1;
        goto protocol_read_ota_start_exit;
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
    if (uart_enter_xmodem_mode(param->fireware_path, param->fireware_size) != JOYINSIDE_ERR_OK) {
        joyinside_log_err("enter xmodem mode fail");
        payload[0] = READ_OTA_START_FAIL;
        send_offset = 1;
        goto protocol_read_ota_start_exit;
    }

protocol_read_ota_start_exit:

    if (param) {
        free(param);
    }
    uart_protocol_xmodem_send(PROTOCOL_CMD_READ_OTA_START_RSP, payload, send_offset);
}


/**
 * @brief US673 本地串口烧录(上位机经原生USB下发, 写us673_ota分区后复用us673_ota_start升级)
 *
 * 三命令串行进行, 只经USB触发, 用文件内static累积md5/状态。
 * ack/进度一律用日志行回传(USB侧结构化响应从UART1出, PC看不到), PC靠日志正则匹配。
 */
#define LOTA_CHUNK_MAX 480          // 单DATA帧data上限(500内且4字节整数倍), 与PC分块一致
static mbedtls_md5_context _lota_md5_ctx;
static bool _lota_md5_inited;
static uint8_t _lota_expected_md5[16];
static uint32_t _lota_mcu_size;
static uint32_t _lota_next_seq;     // 期望的下一帧seq(严格递增), begin复位, 用于越界/乱序防御
static uint32_t _lota_written;      // 已接收固件字节数, 用于总量越界防御

void protocol_us673_lota_begin(uint8_t *data, uint16_t len, void *user_data)
{
    (void)user_data;
    // payload = mcu_size(4B小端) + md5(16B原始) = 20B
    if (data == NULL || len < 20) {
        joyinside_log_err("[LOTA] begin err=4");   // payload过短
        return;
    }
    // 并发守卫: us673_ota分区与升级引擎(us673_ota_start)被网络OTA与本地LOTA共享,
    // 严禁并发。若US673升级已在途, 此刻擦分区/起升级会毁掉在途写入 → 拒绝。
    if (us673_ota_is_running()) {
        joyinside_log_err("[LOTA] begin err=5");   // US673升级在途, 拒绝本地烧录
        return;
    }
    _lota_mcu_size = (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
                     ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
    memcpy(_lota_expected_md5, data + 4, 16);
    joyinside_log_info("[LOTA] recv, size=%u", (unsigned)_lota_mcu_size);

    // 共享helper: 查分区 + 校验size<=分区容量 + 复位状态(擦除改为feed时按扇区惰性擦, begin快速返回)
    int r = us673_ota_recv_begin(_lota_mcu_size);
    if (r != 0) {
        joyinside_log_err("[LOTA] begin err=%d", r);
        return;
    }
    if (_lota_md5_inited) {
        mbedtls_md5_free(&_lota_md5_ctx);
    }
    mbedtls_md5_init(&_lota_md5_ctx);
    mbedtls_md5_starts(&_lota_md5_ctx);
    _lota_md5_inited = true;
    _lota_next_seq = 0;
    _lota_written = 0;
    joyinside_log_info("[LOTA] begin ok");
}

void protocol_us673_lota_data(uint8_t *data, uint16_t len, void *user_data)
{
    (void)user_data;
    // payload = seq(4B小端) + data(<=480B, 4字节对齐)
    if (data == NULL || len < 4) {
        joyinside_log_err("[LOTA] data err: short");
        return;
    }
    if (!_lota_md5_inited) {
        joyinside_log_err("[LOTA] data err: no begin");
        return;
    }
    uint32_t seq = (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
                   ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
    const uint8_t *chunk = data + 4;
    int chunk_len = (int)len - 4;

    // 越界防御(别信任PC下发的seq/长度): 分块固定<=480B; seq须严格顺序递增;
    // 累计写入不得超过BEGIN声明的mcu_size (feed按内部偏移顺序写, 对应seq*480)
    if (chunk_len <= 0 || chunk_len > LOTA_CHUNK_MAX) {
        joyinside_log_err("[LOTA] data err: len(%d)", chunk_len);
        return;
    }
    if (seq != _lota_next_seq) {
        joyinside_log_err("[LOTA] data err: seq(%u!=%u)", (unsigned)seq, (unsigned)_lota_next_seq);
        return;
    }
    if (_lota_written + (uint32_t)chunk_len > _lota_mcu_size) {
        joyinside_log_err("[LOTA] data err: overflow");
        return;
    }

    // 只累积data字节(不含seq头); PC严格逐帧ack定速, feed按内部偏移顺序写即对应seq*480
    mbedtls_md5_update(&_lota_md5_ctx, chunk, chunk_len);
    if (!us673_ota_recv_feed(chunk, chunk_len)) {
        joyinside_log_err("[LOTA] data err: feed fail");
        return;
    }
    _lota_written += (uint32_t)chunk_len;
    _lota_next_seq++;
    joyinside_log_info("[LOTA] ack=%u", (unsigned)seq);
}

void protocol_us673_lota_end(uint8_t *data, uint16_t len, void *user_data)
{
    (void)data;
    (void)len;
    (void)user_data;
    if (!_lota_md5_inited) {
        joyinside_log_err("[LOTA] verify err");
        return;
    }
    us673_ota_recv_flush();

    uint8_t calc_md5[16];
    mbedtls_md5_finish(&_lota_md5_ctx, calc_md5);
    mbedtls_md5_free(&_lota_md5_ctx);
    _lota_md5_inited = false;

    if (memcmp(calc_md5, _lota_expected_md5, 16) == 0) {
        joyinside_log_info("[LOTA] verify ok");
        // us673_ota_start自会打 "US673 OTA: N% (x/y)" 进度并最终重启
        us673_ota_start(_lota_mcu_size);
    } else {
        joyinside_log_err("[LOTA] verify err");
    }
}

// US673 本地烧录传输进行中(begin成功~end之间)返回true。DATA帧高频, 供UART层在烧录期抑制
// 整帧hexdump/组帧调试刷屏(否则每帧数十行日志经USB逐行写出, 拖慢烧录到分钟级)。
bool us673_lota_transfer_active(void)
{
    return _lota_md5_inited;
}

// 复位本地烧录接收态(供 UART 层在检测到中止残留时调用): 释放 md5、清进行中标志与序号/字节计数,
// 使下一次 BEGIN 能干净重来。分区写入游标由 us673_ota_recv_begin 自行复位。
void us673_lota_reset(void)
{
    if (_lota_md5_inited) {
        mbedtls_md5_free(&_lota_md5_ctx);
        _lota_md5_inited = false;
    }
    _lota_next_seq = 0;
    _lota_written = 0;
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
    {PROTOCOL_CMD_SET_MODEL_PID_REQ,        PROTOCOL_CMD_SET_MODEL_PID_RSP,         NULL,                       protocol_write_pid              },
    {PROTOCOL_CMD_RESTART_REQ,              PROTOCOL_CMD_RESTART_RSP,               NULL,                       protocol_restart                },
    {PROTOCOL_CMD_FACTORY_RESET_REQ,        PROTOCOL_CMD_FACTORY_RESET_RSP,         NULL,                       protocol_factory_reset          },
    {PROTOCOL_CMD_SLEEP_REQ,                PROTOCOL_CMD_SLEEP_RSP,                 NULL,                       protocol_sleep                 },
    {PROTOCOL_CMD_PROP_CHANGE_REPORT,       PROTOCOL_CMD_PROP_CHANGE_REPORT_RSP,    NULL,                       protocol_prop_change            },
    {PROTOCOL_CMD_EVENT_TRIGGER_REPORT,     PROTOCOL_CMD_EVENT_TRIGGER_REPORT_RSP,  NULL,                       protocol_event_notify           },
    {PROTOCOL_CMD_PROP_NOTIFY_REPORT,       PROTOCOL_CMD_PROP_NOTIFY_REPORT_RSP,    NULL,                       protocol_prop_notify            },
    {PROTOCOL_CMD_VOLUME_GET_REQ,           PROTOCOL_CMD_VOLUME_GET_RSP,            NULL,                       protocol_read_local_volume      },
    {PROTOCOL_CMD_VOLUME_SET_REQ,           PROTOCOL_CMD_VOLUME_SET_RSP,            NULL,                       protocol_write_local_volume     },
    {PROTOCOL_CMD_TONE_GET_REQ,             PROTOCOL_CMD_TONE_GET_RSP,              NULL,                       protocol_read_local_tone        },
    {PROTOCOL_CMD_TONE_SET_REQ,             PROTOCOL_CMD_TONE_SET_RSP,              NULL,                       protocol_write_local_tone       },
    {PROTOCOL_CMD_DIALOGUE_STATUS_REQ,      PROTOCOL_CMD_DIALOGUE_STATUS_RSP,       NULL,                       protocol_read_local_dialogue    },
    {PROTOCOL_CMD_AUDIO_INTERUPTION_REQ,    PROTOCOL_CMD_AUDIO_INTERUPTION_RSP,     NULL,                       protocol_inter_local_dialogue   },

    {PROTOCOL_CMD_AUDIO_MIC_ENABLE_REQ,     PROTOCOL_CMD_AUDIO_MIC_ENABLE_RSP,      NULL,                       protocol_audio_enable},
    {PROTOCOL_CMD_AUDIO_STOP_REQ,           PROTOCOL_CMD_AUDIO_STOP_RSP,            NULL,                       protocol_audio_stop},
    {PROTOCOL_CMD_AUDIO_TTS_ENABLE_REQ,     PROTOCOL_CMD_AUDIO_TTS_ENABLE_RSP,      NULL,                       protocol_audio_tts_enable},

    {PROTOCOL_CMD_TIME_SYNC,                PROTOCOL_CMD_TIME_SYNC_RSP,             protocol_write_time,        NULL                            },
    {PROTOCOL_CMD_MODEL_STATUS_CHANGE,      PROTOCOL_CMD_MODEL_STATUS_CHANGE_RSP,   protocol_write_model_status,NULL                            },
    {PROTOCOL_CMD_KEEPALIVE,                PROTOCOL_CMD_KEEPALIVE_RSP,             protocol_write_ping,        NULL                            },
    {PROTOCOL_CMD_TIMER_SWITCH,             PROTOCOL_CMD_TIMER_SWITCH_RSP,          protocol_write_timer_switch,NULL                            },
    {PROTOCOL_CMD_PROP_READ,                PROTOCOL_CMD_PROP_READ_RSP,             NULL,                       protocol_prop_read_rsp_cb       },
    {PROTOCOL_CMD_METHOD_WEITE,             PROTOCOL_CMD_METHOD_WRITE_RSP,          NULL,                       protocol_prop_write_rsp_cb      },
    {PROTOCOL_CMD_METHOD_INVOKE_ACTION,     PROTOCOL_CMD_METHOD_INVOKE_ACTION_RSP,  NULL,                       protocol_invoke_action_rsp_cb   },
    {PROTOCOL_CMD_REQ_PROP_NOTIFY_ALL,      PROTOCOL_CMD_REQ_PROP_NOTIFY_ALL_RSP,   NULL,                       protocol_req_notify_all_resp_cb },
    {PROTOCOL_CMD_WRITE_DIALOGUE_STATUS,PROTOCOL_CMD_WRITE_DIALOGUE_STATUS_RSP,     protocol_write_dialogue,    NULL                            },
    {PROTOCOL_CMD_TTS_SENTENCE,             PROTOCOL_CMD_TTS_SENTENCE_RSP,          protocol_write_tts_sentence,NULL                            },
    {PROTOCOL_CMD_TEXT2SPEECH_REQ,          PROTOCOL_CMD_TEXT2SPEECH_RSP,           NULL,                       protocol_text_to_speech                            },
    {PROTOCOL_CMD_WRITE_OTA_START,          PROTOCOL_CMD_WRITE_OTA_START_RSP,       NULL,                       NULL                            },
    {PROTOCOL_CMD_READ_OTA_START,           PROTOCOL_CMD_READ_OTA_START_RSP,        NULL,                       protocol_read_ota_start         },

    // Factory mode protocol
    {PROTOCOL_CMD_FACTORY_TEST_START_REQ,   PROTOCOL_CMD_FACTORY_TEST_START_RSP,    NULL,                       uart_factory_initialize         },
    {PROTOCOL_CMD_FACTORY_WRITE_WIFI_INFO,  PROTOCOL_CMD_FACTORY_WRITE_WIFI_INFO_RSP, NULL,                     uart_factory_wifi_info          },
    {PROTOCOL_CMD_FACTORY_READ_VERSION,     PROTOCOL_CMD_FACTORY_READ_VERSION_RSP,  NULL,                       uart_read_version               },
    {PROTOCOL_CMD_FACTORY_READ_WIFI_STATUS, PROTOCOL_CMD_FACTORY_READ_WIFI_STATUS_RSP, NULL,                    uart_read_wifi_status           },
    {PROTOCOL_CMD_FACTORY_RAPID_TEST_CMD,   PROTOCOL_CMD_FACTORY_RAPID_TEST_CMD_RSP,NULL,                       uart_factory_rapid_test_cmd     },
    {PROTOCOL_CMD_FACTORY_AUDIO_TEST,       PROTOCOL_CMD_FACTORY_AUDIO_TEST_RSP,    NULL,                       uart_factory_audio_test         },
    {PROTOCOL_CMD_FACTORY_PLAY_PROMPT,      PROTOCOL_CMD_FACTORY_PLAY_PROMPT_RSP,   NULL,                       uart_factory_play_prompt        },

    // US673 本地串口烧录 (上位机经原生USB下发)
    {PROTOCOL_CMD_US673_LOTA_BEGIN,         PROTOCOL_CMD_US673_LOTA_BEGIN_RSP,      NULL,                       protocol_us673_lota_begin       },
    {PROTOCOL_CMD_US673_LOTA_DATA,          PROTOCOL_CMD_US673_LOTA_DATA_RSP,       NULL,                       protocol_us673_lota_data        },
    {PROTOCOL_CMD_US673_LOTA_END,           PROTOCOL_CMD_US673_LOTA_END_RSP,        NULL,                       protocol_us673_lota_end         },
};


void protocol_async_process(uint16_t action_id, uint8_t *payload, uint16_t payload_len, void *user_data)
{
    if (!us673_lota_transfer_active())   // 烧录DATA帧高频, 抑制刷屏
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
