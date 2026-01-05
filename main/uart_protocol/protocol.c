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

    int version_len = strlen(VERSION);
    if (version_len > VERSION_SIZE_MAX) {
        version_len = VERSION_SIZE_MAX;
        memcpy(payload, VERSION, VERSION_SIZE_MAX);
    } else {
        memcpy(payload, VERSION, version_len);
    }
    uart_protocol_send(PROTOCOL_CMD_READ_VERSION_RSP, 0, payload, (uint16_t)version_len, 0, NULL, NULL);
}
void protocol_read_wifi_status(uint8_t *data, uint16_t len, void *user_data)
{

}
#define ACCESSKEY_ID_SIZE_MAX       64
void protocol_read_pid(uint8_t *data, uint16_t len, void *user_data)
{

}
void protocol_write_pid(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0x00};

    uint16_t offset = 0;
    uint32_t pid = READ_U32_BE(&data[offset]);
    offset += 4;
    uint32_t appid = READ_U32_BE(&data[offset]);
    offset += 4;
    

    char *tmp = heap_caps_malloc(ACCESSKEY_ID_SIZE_MAX * 3, MALLOC_CAP_SPIRAM);
    if (!tmp) {
        joyinside_log_err("OOM at alloc read_pid tmp string");
        payload[0] = 0xFF;
        goto exit;
    }
    memset(tmp, 0x00, ACCESSKEY_ID_SIZE_MAX * 4);

    char *accesskey_id = tmp;
    char *accesskey_secert = accesskey_id + ACCESSKEY_ID_SIZE_MAX;
    char *vendor_id = accesskey_secert + ACCESSKEY_ID_SIZE_MAX;
    char *dev_type = vendor_id + ACCESSKEY_ID_SIZE_MAX;

    uint8_t accesskey_id_len = data[offset++];
    memcpy(accesskey_id, &data[offset], accesskey_id_len);
    offset += accesskey_id_len;

    uint8_t accesskey_secert_len = data[offset++];
    memcpy(accesskey_secert, &data[offset], accesskey_secert_len);
    offset += accesskey_secert_len;

    uint8_t vendor_id_len = data[offset++];
    memcpy(vendor_id, &data[offset], vendor_id_len);
    offset += vendor_id_len;

    uint8_t feature_version_len = data[offset++];
    uint8_t featuer_version = data[offset++];


    /**
     * @brief 保存等业务逻辑
     * 
     */



    
exit:
    uart_protocol_send(PROTOCOL_CMD_SET_MODEL_PID_RSP, 0, payload, 1, 0, NULL, NULL);
}
void protocol_restart(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0x00};
    uart_protocol_send(PROTOCOL_CMD_RESTART_RSP, 0, payload, 1, 0, NULL, NULL);
}
void protocol_factory_reset(uint8_t *data, uint16_t len, void *user_data)
{
    // factory_reset

    int ret = 0;
    uint8_t payload[1] = {0x00};
    if (ret == 0) {
        payload[0] = 0x00;
    } else {
        payload[0] = 0xff;
    }
    uart_protocol_send(PROTOCOL_CMD_FACTORY_RESET_RSP, 0, payload, 1, 0, NULL, NULL);
}
void protocol_read_local_volume(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0x64}; // 获取音量
    uart_protocol_send(PROTOCOL_CMD_VOLUME_GET_RSP, 0, payload, 1, 0, NULL, NULL);
}
void protocol_write_local_volume(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t volume = data[0];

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
        goto exit;
    }
    memset(role_code, 0x00, role_code_len);
    memcpy(role_code, &data[offset], role_code_len);
    offset += role_code_len;

exit:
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
    uart_protocol_send(PROTOCOL_CMD_MODEL_STATUS_CHANGE, PROTOCOL_CMD_MODEL_STATUS_CHANGE_RSP, data, len, 0, NULL, NULL);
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
    
    {PROTOCOL_CMD_TIME_SYNC,                PROTOCOL_CMD_TIME_SYNC_RSP,             protocol_write_time,        NULL                            },
    {PROTOCOL_CMD_MODEL_STATUS_CHANGE,      PROTOCOL_CMD_MODEL_STATUS_CHANGE_RSP,   protocol_write_model_status,NULL                            },
    {PROTOCOL_CMD_KEEPALIVE,                PROTOCOL_CMD_KEEPALIVE_RSP,             protocol_write_ping,        NULL                            },
    {PROTOCOL_CMD_PROP_READ,                PROTOCOL_CMD_PROP_READ_RSP,             NULL,                       protocol_prop_read_rsp_cb       },
    {PROTOCOL_CMD_METHOD_WEITE,             PROTOCOL_CMD_METHOD_WRITE_RSP,          NULL,                       protocol_prop_write_rsp_cb      },
    {PROTOCOL_CMD_METHOD_INVOKE_ACTION,     PROTOCOL_CMD_METHOD_INVOKE_ACTION_RSP,  NULL,                       protocol_invoke_action_rsp_cb   },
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
