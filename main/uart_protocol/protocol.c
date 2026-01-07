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

#include "joyinside_event.h"
#include "state.h"
#include "afe.h"

/**
 * @brief upstream 
 * 
 */

#include "esp_mac.h"
void protocol_read_mac(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_BASE));
    char payload[18] = {0};
    int actual_len = snprintf(payload, sizeof(payload), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    uart_protocol_send(PROTOCOL_CMD_RAED_MAC_RSP, 0, (uint8_t *)payload, actual_len, 0, NULL, NULL);
}
#include <time.h>
#include "sys/time.h"
void protocol_read_time(uint8_t *data, uint16_t len, void *user_data)
{
#define  TIME_SIZE_MAX        32
    time_t now;
    time(&now);
    uint8_t payload[TIME_SIZE_MAX] = {0};
    int offset = 0;
    PAYLOAD_SET_UINT32(payload, offset, (uint32_t)now);

    uart_protocol_send(PROTOCOL_CMD_READ_TIME_RSP, 0, payload, offset, 0, NULL, NULL);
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
    uart_protocol_send(PROTOCOL_CMD_READ_VERSION_RSP, 0, payload, (uint16_t)version_len, 0, NULL, NULL);
}
void protocol_read_wifi_status(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0x00};
    payload[0] = (uint8_t)get_system_status();

    uart_protocol_send(PROTOCOL_CMD_MODEL_STATUS_RSP, 0, payload, 1, 0, NULL, NULL);
}

#define TMP_STR_SIZE_MAX       64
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
    
    uart_protocol_send(PROTOCOL_CMD_MODEL_PID_RSP, 0, (uint8_t *)payload, slen, 0, NULL, NULL);

    if (payload) {
        heap_caps_free(payload);
    }
}
void protocol_write_pid(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0x00};

    uint16_t offset = 0;
    uint32_t pid = READ_U32_BE(&data[offset]);
    offset += 4;
    uint32_t appid = READ_U32_BE(&data[offset]);
    offset += 4;

    char *tmp = heap_caps_malloc(TMP_STR_SIZE_MAX * 4, MALLOC_CAP_SPIRAM);
    if (!tmp) {
        joyinside_log_err("OOM at alloc read_pid tmp string");
        payload[0] = 0xFF;
        goto protocol_write_pid_exit;
    }
    memset(tmp, 0x00, TMP_STR_SIZE_MAX * 4);

    char *accesskey_id = tmp;
    char *accesskey_secert = accesskey_id + TMP_STR_SIZE_MAX;
    char *vendor_id = accesskey_secert + TMP_STR_SIZE_MAX;

    uint8_t accesskey_id_len = data[offset++];
    memcpy(accesskey_id, &data[offset], accesskey_id_len);
    offset += accesskey_id_len;

    uint8_t accesskey_secert_len = data[offset++];
    memcpy(accesskey_secert, &data[offset], accesskey_secert_len);
    offset += accesskey_secert_len;

    uint8_t vendor_id_len = data[offset++];
    memcpy(vendor_id, &data[offset], vendor_id_len);
    offset += vendor_id_len;

    uint8_t feature_vesrion = data[offset++];

    uint8_t model_id = READ_U16_BE(&data[offset]);
    offset += 2;

    int ret = JOYINSIDE_OK;

    joyinside_log_debug("Set info\n\tpid: %d, appid: %d, feature_version: %d", pid, appid, feature_vesrion);
    joyinside_log_debug("\taccesskey_id(%d): %s\n", accesskey_id_len, accesskey_id);
    joyinside_log_debug("\taccesskey_secert(%d): %s\n", accesskey_secert_len, accesskey_secert);
    joyinside_log_debug("\tvendorid(%d): %s\n", vendor_id_len, vendor_id);
    joyinside_log_debug("\tfeture_version: %d", feature_vesrion);
    joyinside_log_debug("\tmodel_id: %d", model_id);

    ret = set_info_by_key(JOYINSIDE_KV_DEV_PID, (char *)&pid, sizeof(pid));
    if ( ret == JOYINSIDE_OK) {
        char tmp[32] = {0x00};
        snprintf(tmp, sizeof(tmp), "%d", appid);
        ret = set_info_by_key(JOYINSIDE_KV_JOYINSIDE_APPID, tmp, strlen(tmp));
    }

    if ( ret == JOYINSIDE_OK)
        ret = set_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID, (char *)accesskey_id, accesskey_id_len);

    if ( ret == JOYINSIDE_OK)
        ret = set_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT, (char *)accesskey_secert, accesskey_secert_len);
    
    if ( ret == JOYINSIDE_OK)
        ret = set_info_by_key(JOYINSIDE_KV_JOYINSIDE_VENDORID, (char *)vendor_id, vendor_id_len);
    
    if (ret == JOYINSIDE_OK) 
        ret = set_info_by_key(JOYINSIDE_KV_DEV_FEATURE_VERSION, (char *)&feature_vesrion, sizeof(feature_vesrion));

    if (ret == JOYINSIDE_OK)
        ret = set_info_by_key(JOYINSIDE_KV_DEV_MODEL_ID, (char *)&model_id, sizeof(model_id)); 

    if (ret != JOYINSIDE_OK) {
        joyinside_kv_del(JOYINSIDE_KV_DEV_MODEL_ID);
        joyinside_kv_del(JOYINSIDE_KV_DEV_FEATURE_VERSION);
        joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_VENDORID);
        joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT);
        joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID);
        joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_APPID);
        joyinside_kv_del(JOYINSIDE_KV_DEV_PID);
        
        payload[0] = 0xFF;
    } 
    
    joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK);
   
protocol_write_pid_exit:
    uart_protocol_send(PROTOCOL_CMD_SET_MODEL_PID_RSP, 0, payload, 1, 0, NULL, NULL);

    if (tmp) {
        heap_caps_free(tmp);
    }
}
void protocol_restart(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0x00};
    uart_protocol_send(PROTOCOL_CMD_RESTART_RSP, 0, payload, 1, 0, NULL, NULL);

    joyinside_set_event(JOYINSIDE_EVENT_REBOOT);
}
void protocol_factory_reset(uint8_t *data, uint16_t len, void *user_data)
{
    // factory_reset
    int ret = joyinside_set_event(JOYINSIDE_EVENT_RESET);;
    uint8_t payload[1] = {0x00};
    if (ret == 0) {
        payload[0] = 0x00;
    } else {
        payload[0] = 0xff;
    }
    uart_protocol_send(PROTOCOL_CMD_FACTORY_RESET_RSP, 0, payload, 1, 0, NULL, NULL);
}
#include "esp_board_init.h"
void protocol_read_local_volume(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0x00}; // 获取音量
    int vol = 80;
    esp_audio_get_play_vol(&vol);
    payload[0] = (uint8_t)vol;
    uart_protocol_send(PROTOCOL_CMD_VOLUME_GET_RSP, 0, payload, 1, 0, NULL, NULL);
}
void protocol_write_local_volume(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t vol = data[0];
    esp_audio_set_play_vol(vol);

    uint8_t payload[1] = {0x00};
    uart_protocol_send(PROTOCOL_CMD_VOLUME_SET_RSP, 0, payload, 1, 0, NULL, NULL);
}
void protocol_read_local_tone(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t tone[32] = {0};


    uart_protocol_send(PROTOCOL_CMD_TONE_GET_RSP, 0, tone, 32, 0, NULL, NULL);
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
    uart_protocol_send(PROTOCOL_CMD_TONE_SET_RSP, 0, payload, 1, 0, NULL, NULL);
}
void protocol_read_local_dialogue(uint8_t *data, uint16_t len, void *user_data)
{
    // 获取状态
    uint8_t payload[1] = {0x00};

    uart_protocol_send(PROTOCOL_CMD_DIALOGUE_STATUS_RSP, 0, payload, 1, 0, NULL, NULL);
}
void protocol_inter_local_dialogue(uint8_t *data, uint16_t len, void *user_data)
{
    /* 打断当前语言对话 */

    uart_protocol_send(PROTOCOL_CMD_AUDIO_INTERUPTION_RSP, 0, NULL, 0, 0, NULL, NULL);
}

void protocol_mic_enable(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t enable = data[0];
    joyinside_log_debug(">>>>>>>>>>> mic status: %d", enable);
    set_mic_status(enable);

    uint8_t payload[1] = {0x00};
    payload[0] = 0x00;

    uart_protocol_send(PROTOCOL_CMD_AUDIO_MIC_ENABLE_RSP, 0, payload, 1, 0, NULL, NULL);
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

    uart_protocol_send(PROTOCOL_CMD_TIME_SYNC, PROTOCOL_CMD_TIME_SYNC_RSP, payload, offset, 0, NULL, NULL);
}
void protocol_write_model_status(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0};
    payload[0] = get_system_status();
    uart_protocol_send(PROTOCOL_CMD_MODEL_STATUS_CHANGE, PROTOCOL_CMD_MODEL_STATUS_CHANGE_RSP, payload, 1, 0, NULL, NULL);
}
void protocol_write_ping(uint8_t *data, uint16_t len, void *user_data)
{
    uart_protocol_send(PROTOCOL_CMD_KEEPALIVE, PROTOCOL_CMD_KEEPALIVE_RSP, NULL, 0, 0, NULL, NULL);
}
void protocol_write_dialogue(uint8_t *data, uint16_t len, void *user_data)
{
    uart_protocol_send(PROTOCOL_CMD_WRITE_DIALOGUE_STATUS, PROTOCOL_CMD_WRITE_DIALOGUE_STATUS_RSP, data, len, 0, NULL, NULL);
}
void protocol_write_tts_sentence(uint8_t *data, uint16_t len, void *user_data)
{
    uart_protocol_send(PROTOCOL_CMD_TTS_SENTENCE, PROTOCOL_CMD_TTS_SENTENCE_RSP, data, len, 0, NULL, NULL);
}
void protocol_write_ota_start(uint8_t *data, uint16_t len, void *user_data)
{
    // 待定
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
    {PROTOCOL_CMD_PROP_CHANGE_REPORT,       PROTOCOL_CMD_PROP_CHANGE_REPORT_RSP,    NULL,                       protocol_prop_change            },
    {PROTOCOL_CMD_EVENT_TRIGGER_REPORT,     PROTOCOL_CMD_EVENT_TRIGGER_REPORT_RSP,  NULL,                       protocol_event_notify           },
    {PROTOCOL_CMD_PROP_NOTIFY_REPORT,       PROTOCOL_CMD_PROP_NOTIFY_REPORT_RSP,    NULL,                       protocol_prop_notify            },
    {PROTOCOL_CMD_VOLUME_GET_REQ,           PROTOCOL_CMD_VOLUME_GET_RSP,            NULL,                       protocol_read_local_volume      },
    {PROTOCOL_CMD_VOLUME_SET_REQ,           PROTOCOL_CMD_VOLUME_SET_RSP,            NULL,                       protocol_write_local_volume     },
    {PROTOCOL_CMD_TONE_GET_REQ,             PROTOCOL_CMD_TONE_GET_RSP,              NULL,                       protocol_read_local_tone        },
    {PROTOCOL_CMD_TONE_SET_REQ,             PROTOCOL_CMD_TONE_SET_RSP,              NULL,                       protocol_write_local_tone       },
    {PROTOCOL_CMD_DIALOGUE_STATUS_REQ,      PROTOCOL_CMD_DIALOGUE_STATUS_RSP,       NULL,                       protocol_read_local_dialogue    },
    {PROTOCOL_CMD_AUDIO_INTERUPTION_REQ,    PROTOCOL_CMD_AUDIO_INTERUPTION_RSP,     NULL,                       protocol_inter_local_dialogue   },

    {PROTOCOL_CMD_AUDIO_MIC_ENABLE_REQ,     PROTOCOL_CMD_AUDIO_INTERUPTION_RSP,     NULL,                       protocol_mic_enable},
    
    {PROTOCOL_CMD_TIME_SYNC,                PROTOCOL_CMD_TIME_SYNC_RSP,             protocol_write_time,        NULL                            },
    {PROTOCOL_CMD_MODEL_STATUS_CHANGE,      PROTOCOL_CMD_MODEL_STATUS_CHANGE_RSP,   protocol_write_model_status,NULL                            },
    {PROTOCOL_CMD_KEEPALIVE,                PROTOCOL_CMD_KEEPALIVE_RSP,             protocol_write_ping,        NULL                            },
    {PROTOCOL_CMD_PROP_READ,                PROTOCOL_CMD_PROP_READ_RSP,             NULL,                       protocol_prop_read_rsp_cb       },
    {PROTOCOL_CMD_METHOD_WEITE,             PROTOCOL_CMD_METHOD_WRITE_RSP,          NULL,                       protocol_prop_write_rsp_cb      },
    {PROTOCOL_CMD_METHOD_INVOKE_ACTION,     PROTOCOL_CMD_METHOD_INVOKE_ACTION_RSP,  NULL,                       protocol_invoke_action_rsp_cb   },
    {PROTOCOL_CMD_REQ_PROP_NOTIFY_ALL,      PROTOCOL_CMD_REQ_PROP_NOTIFY_ALL_RSP,   NULL,                       protocol_req_notify_all_resp_cb },
    {PROTOCOL_CMD_WRITE_DIALOGUE_STATUS_RSP,PROTOCOL_CMD_WRITE_DIALOGUE_STATUS_RSP, protocol_write_dialogue,    NULL                            },
    {PROTOCOL_CMD_TTS_SENTENCE,             PROTOCOL_CMD_TTS_SENTENCE_RSP,          protocol_write_tts_sentence,NULL                            },
    {PROTOCOL_CMD_OTA_START,                PROTOCOL_CMD_OTA_START_RSP,             protocol_write_ota_start,   NULL                            },
};


void protocol_async_process(uint16_t action_id, uint8_t *payload, uint16_t payload_len, void *user_data)
{
    joyinside_log_debug("protocol_async_process action_id: %d, payload_len: %d", action_id, payload_len);
    int process_table_size = sizeof(protocol_msg_process_table) / sizeof(protocol_msg_process_t);
    for (int i = 0; i < process_table_size; i++) {
        if (action_id == protocol_msg_process_table[i].action_id_req) {
            protocol_msg_process_table[i].protocol_res(payload, payload_len, user_data);
        }
    }
}
