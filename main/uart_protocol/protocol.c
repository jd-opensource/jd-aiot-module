#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include "sys/time.h"
// #include "esp_err.h"
#include "esp_mac.h"

#include "uart_handler.h"
#include "spec_protocol.h"
#include "joyinside_common.h"
#include "protocol.h"
#include "dev_info.h"
#include "hal_kv_db.h"
#include "hal_err.h"
#include "hal_log.h"
#include "event_definitions.h"
#include "uart_factory.h"
#include "version.h"
#include "global.h"

// #include "state.h"
#include "xmodem_ota.h"



#define UART_PROTOCOL_DELAY_TIME        (200)

/**
 * @brief upstream 
 * 
 */
void protocol_read_mac(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_BT));
    char payload[18] = {0};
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
    payload[0] = (uint8_t)get_system_status();


    uart_protocol_raw_send(PROTOCOL_CMD_MODEL_STATUS_RSP, payload, 1);
}

#define TMP_STR_SIZE_MAX    64
void protocol_read_pid(uint8_t *data, uint16_t len, void *user_data)
{
    int ret = 0, slen = 0;
    char *payload = (char *)malloc(TMP_STR_SIZE_MAX * 5);
    if (!payload) {
        hal_log_err("OOM at alloc read_pid tmp string");
        goto protocol_read_pid_exit;
    }
    memset(payload, 0x00, TMP_STR_SIZE_MAX * 5);
    char *ptr = payload;
    
    int pid = 0, appid = 0;
    ret += get_info_by_key(KV_DEV_PID, (char *)&pid, sizeof(pid));
    pid = READ_U32_BE((uint8_t *)&pid);
    memcpy(ptr, &pid, sizeof(pid)); ptr += sizeof(pid);
    
    char appid_str[32] = {0x00};
    ret += get_info_by_key(KV_DEV_APPID, appid_str, sizeof(appid_str));
    appid = atoi(appid_str);
    appid = READ_U32_BE((uint8_t *)&appid);
    memcpy(ptr, &appid, sizeof(appid)); ptr += sizeof(appid);

    ret += get_info_by_key(KV_ACCESSKEY_ID, ptr+1, TMP_STR_SIZE_MAX);
    uint8_t accesskey_id_len = strlen((char *)ptr+1);
    *ptr = accesskey_id_len; ptr += accesskey_id_len + 1;

    ret += get_info_by_key(KV_ACCESSKEY_SECERT, ptr + 1, TMP_STR_SIZE_MAX);
    uint8_t accesskey_secert_len = strlen((char *)ptr+1);
    *ptr = accesskey_secert_len; ptr += accesskey_secert_len + 1;

    ret += get_info_by_key(KV_VENDORID, ptr + 1, TMP_STR_SIZE_MAX);
    uint8_t vendor_id_len = strlen((char *)ptr+1);
    *ptr = vendor_id_len; ptr += vendor_id_len + 1;
    uint8_t feature_version = 0;
    ret += get_info_by_key(KV_DEV_FEATURE_VERSION, (char *)&feature_version, sizeof(feature_version));
    *ptr = feature_version; ptr ++;

    uint16_t model_id = 0;
    ret += get_info_by_key(KV_DEV_MODEL_ID, (char *)&model_id, sizeof(model_id));
    model_id = READ_U16_BE((uint8_t *)&model_id);
    memcpy(ptr, &model_id, sizeof(model_id)); ptr+=sizeof(model_id);

    slen = ptr - payload;

protocol_read_pid_exit:
    
    uart_protocol_raw_send(PROTOCOL_CMD_MODEL_PID_RSP, (uint8_t *)payload, slen);

    if (payload) {
        free(payload);
    }
}

void protocol_query_ble_bind_status(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[7] = {0};
    ble_bind_info_t bind_info;
    int ret = get_ble_bind_info(&bind_info);
    if (ret < 0) {
        hal_log_err("get ble bind info failed: %d", ret);
    }
    if (bind_info.status != BLE_BIND_STATUS_FALSE) {
        payload[0] = 1;
        memcpy(payload + 1, bind_info.mac, 6);
    }
    
    uart_protocol_raw_send(PROTOCOL_CMD_QUERY_BLE_BIND_STATUS_RSP, payload, 7);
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
    
    tmp = (char *)malloc(TMP_STR_SIZE_MAX * 4);
    if ( !tmp ) {
        hal_log_err("OOM at alloc read_pid tmp string");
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

    int ret = HAL_ERR_OK;

    hal_log_debug("Set info\n\tpid: %d, appid: %d, feature_version: %d", pid, appid, feature_vesrion);
    hal_log_debug("\taccesskey_id(%d): %s\n", accesskey_id_len, accesskey_id);
    hal_log_debug("\taccesskey_secert(%d): %s\n", accesskey_secert_len, accesskey_secert);
    hal_log_debug("\tvendorid(%d): %s\n", vendor_id_len, vendor_id);
    hal_log_debug("\tfeture_version: %d", feature_vesrion);
    hal_log_debug("\tmodel_id: %d", model_id);

    int _pid = 0, _need_write = 1;
    ret = get_info_by_key(KV_DEV_PID, (char *)&_pid, sizeof(_pid));
    if ( ret == HAL_ERR_OK && _pid == pid ) {
        _need_write = 0;
    }
    if (_need_write ) {
        if (set_info_by_key(KV_DEV_PID, (char *)&pid, sizeof(pid)) != HAL_ERR_OK) {
            hal_log_err("Save pid error.");
            payload[0] = 0xFF;
            goto protocol_write_pid_exit;
        }
    }

    _need_write = 1;
    memset(tmp, 0x00, TMP_STR_SIZE_MAX);
    if (get_info_by_key(KV_DEV_APPID, tmp, TMP_STR_SIZE_MAX) == HAL_ERR_OK) {
        if (atoi(tmp) == (int)appid) {
            _need_write = 0;
        }
    }
    if (_need_write) {
        memset(tmp, 0x00, TMP_STR_SIZE_MAX);
        snprintf(tmp, TMP_STR_SIZE_MAX, "%d", (int)appid);
        if (set_info_by_key(KV_DEV_APPID, tmp, strlen(tmp)) != HAL_ERR_OK) {
            hal_log_err("Save appid error.");
            payload[0] = 0xFF;
            goto protocol_write_pid_exit;
        }
    }


    _need_write = 0;
    memset(tmp, 0x00, TMP_STR_SIZE_MAX);
    if (get_info_by_key(KV_ACCESSKEY_ID, tmp, TMP_STR_SIZE_MAX) == HAL_ERR_OK) {
        if ((strlen(tmp) == accesskey_id_len) && (strcmp(tmp, accesskey_id) == 0)) {
            _need_write = 0;
        }
    }
    if (_need_write) {
        if (set_info_by_key(KV_ACCESSKEY_ID, accesskey_id, accesskey_id_len) != HAL_ERR_OK) {
            hal_log_err("Save accesskey_id error.");
            payload[0] = 0xFF;
            goto protocol_write_pid_exit;
        }
    }

    _need_write = 0;
    memset(tmp, 0x00, TMP_STR_SIZE_MAX);
    if (get_info_by_key(KV_ACCESSKEY_SECERT, tmp, TMP_STR_SIZE_MAX) == HAL_ERR_OK) {
        if ((strlen(tmp) == accesskey_secert_len) && (strcmp(tmp, accesskey_secert) == 0)) {
            _need_write = 0;
        }
    }
    if (_need_write) {
        if (set_info_by_key(KV_ACCESSKEY_SECERT, accesskey_secert, accesskey_secert_len) != HAL_ERR_OK) {
            hal_log_err("Save accesskey_secert error.");
            payload[0] = 0xFF;
            goto protocol_write_pid_exit;
        }
    }

    _need_write = 0;
    memset(tmp, 0x00, TMP_STR_SIZE_MAX);
    if (get_info_by_key(KV_VENDORID, tmp, TMP_STR_SIZE_MAX) == HAL_ERR_OK) {
        if ((strlen(tmp) == vendor_id_len) && (strcmp(tmp, vendor_id) == 0)) {
            _need_write = 0;
        }
    }
    if (_need_write) {
        if (set_info_by_key(KV_VENDORID, vendor_id, vendor_id_len) != HAL_ERR_OK) {
            hal_log_err("Save vendor_id error.");
            payload[0] = 0xFF;
            goto protocol_write_pid_exit;
        }
    }

    _need_write = 1;
    uint8_t old_version = 0;
    if (get_info_by_key(KV_DEV_FEATURE_VERSION, (char *)&old_version, sizeof(old_version)) == HAL_ERR_OK) {
        if (old_version == feature_vesrion) {
            _need_write = 0;
        }
    }
    if (_need_write) {
        if (set_info_by_key(KV_DEV_FEATURE_VERSION, 
                (char *)&feature_vesrion, sizeof(feature_vesrion)) != HAL_ERR_OK) {
            hal_log_err("Save feature_vesrion error.");
            payload[0] = 0xFF;
            goto protocol_write_pid_exit;
        }
    }
    
     _need_write = 1;
    uint16_t old_model_id = 0;
    if (get_info_by_key(KV_DEV_MODEL_ID, (char *)&old_model_id, sizeof(old_model_id)) == HAL_ERR_OK) {
        if (old_model_id == model_id) {
            _need_write = 0;
        }
    }
    if (_need_write) {
        if (set_info_by_key(KV_DEV_MODEL_ID, 
                (char *)&model_id, sizeof(model_id)) != HAL_ERR_OK) {
            hal_log_err("Save model_id error.");
            payload[0] = 0xFF;
            goto protocol_write_pid_exit;
        }
    }

protocol_write_pid_exit:

    if (payload[0] == 0xFF) {
        hal_kv_del(KV_DEV_MODEL_ID);
        hal_kv_del(KV_DEV_FEATURE_VERSION);
        hal_kv_del(KV_VENDORID);
        hal_kv_del(KV_ACCESSKEY_SECERT);
        hal_kv_del(KV_ACCESSKEY_ID);
        hal_kv_del(KV_DEV_APPID);
        hal_kv_del(KV_DEV_PID);
    }

    event_manager_post_event(SYSTEM_EVENT_INFO_CHECK, NULL, 0, portMAX_DELAY);

    uart_protocol_raw_send(PROTOCOL_CMD_SET_MODEL_PID_RSP, payload, 1);

    if (tmp) {
        free(tmp);
    }

    return;
}
void protocol_restart(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0x00};
    uart_protocol_raw_send(PROTOCOL_CMD_RESTART_RSP, payload, 1);

    event_manager_post_event(SYSTEM_EVENT_REBOOT, NULL, 0, portMAX_DELAY);
}
void protocol_factory_reset(uint8_t *data, uint16_t len, void *user_data)
{
    esp_err_t err = event_manager_post_event(SYSTEM_EVENT_RESET, NULL, 0, portMAX_DELAY);
    uint8_t payload[1] = {0x00};
    if (err == ESP_OK) {
        payload[0] = 0x00;
    } else {
        payload[0] = 0xff;
    }
    uart_protocol_raw_send(PROTOCOL_CMD_FACTORY_RESET_RSP, payload, 1);
}

void protocol_read_local_volume(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0x00}; // 获取音量
    // int vol = 80;
    // esp_audio_get_play_vol(&vol);
    // payload[0] = (uint8_t)vol;
    uart_protocol_raw_send(PROTOCOL_CMD_VOLUME_GET_RSP, payload, 1);
}

void protocol_write_local_volume(uint8_t *data, uint16_t len, void *user_data)
{
    // uint8_t vol = data[0];
    // esp_audio_set_play_vol(vol);
    uint8_t payload[1] = {0x00};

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
    char *role_code = (char *)malloc(role_code_len);
    if (!role_code) {
        hal_log_err("OOM at alloc role code string");
        payload[0] = 0xFF;
        goto protocol_write_local_tone_exit;
    }
    memset(role_code, 0x00, role_code_len);
    memcpy(role_code, &data[offset], role_code_len);
    offset += role_code_len;

    hal_log_debug("voice_speed:%d, voice_volume:%d, role_code_len:%d", voice_speed, voice_volume, role_code);

protocol_write_local_tone_exit:
    uart_protocol_raw_send(PROTOCOL_CMD_TONE_SET_RSP, payload, 1);
}
void protocol_read_local_dialogue(uint8_t *data, uint16_t len, void *user_data)
{
    // 获取状态
    uint8_t payload[1] = {0x00};

    uart_protocol_raw_send(PROTOCOL_CMD_DIALOGUE_STATUS_RSP, payload, 1);
}
void protocol_inter_local_dialogue(uint8_t *data, uint16_t len, void *user_data)
{
    /* 打断当前语言对话 */

    uart_protocol_raw_send(PROTOCOL_CMD_AUDIO_INTERUPTION_RSP, NULL, 0);
}

void protocol_mic_enable(uint8_t *data, uint16_t len, void *user_data)
{
    // uint8_t enable = data[0];
    // hal_log_debug(">>>>>>>>>>> mic status: %d", enable);
    // set_mic_status(enable);


    uart_protocol_raw_send(PROTOCOL_CMD_AUDIO_MIC_ENABLE_RSP, NULL, 0);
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

    // uart_protocol_raw_send(PROTOCOL_CMD_TIME_SYNC, payload, offset);
    uart_protocol_send(PROTOCOL_CMD_TIME_SYNC, PROTOCOL_CMD_TIME_SYNC_RSP, payload, offset, UART_PROTOCOL_DELAY_TIME, NULL, NULL);
}
void protocol_write_model_status(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1] = {0};
    payload[0] = get_system_status();

    uart_protocol_raw_send(PROTOCOL_CMD_MODEL_STATUS_CHANGE, payload, 1);

}

void protocol_reset_notify(uint8_t *data, uint16_t len, void *user_data)
{
    uart_protocol_raw_send(PROTOCOL_CMD_RESET_NOTIFY_REQ, NULL, 0);
}

#define BLE_BIND_DATA_SEND_TIMEOUT      2000
void protocol_notify_ble_bind_status(uint8_t *data, uint16_t len, void *user_data)
{
    if (!data || len < 6) {
        hal_log_err("data is null or len(%d) < 6", len);
        return ;
    }

    uart_protocol_raw_send(PROTOCOL_CMD_NOTIFY_BLE_BIND_STATUS, data, len);
}

void protocol_write_ping(uint8_t *data, uint16_t len, void *user_data)
{
    // uart_protocol_send(PROTOCOL_CMD_KEEPALIVE, PROTOCOL_CMD_KEEPALIVE_RSP, NULL, 0, UART_PROTOCOL_DELAY_TIME, NULL, NULL);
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
    uart_protocol_send(PROTOCOL_CMD_WRITE_DIALOGUE_STATUS, PROTOCOL_CMD_WRITE_DIALOGUE_STATUS_RSP, data, len, UART_PROTOCOL_DELAY_TIME, NULL, NULL);
}
void protocol_write_tts_sentence(uint8_t *data, uint16_t len, void *user_data)
{
    uart_protocol_send(PROTOCOL_CMD_TTS_SENTENCE, PROTOCOL_CMD_TTS_SENTENCE_RSP, data, len, UART_PROTOCOL_DELAY_TIME, NULL, NULL);
}

#define READ_OTA_START_SUCEESS      (0x01)
#define READ_OTA_START_FAIL         (0x00)
#define VERSION_LEN_MAX             (32)
#define CRC32_SIZE                  (4)
#define MD5_SIZE                    (16)

void protocol_read_ota_start(uint8_t *data, uint16_t len, void *user_data)
{
    // int ret = -1;
    uint8_t payload[PROTOCOL_PAYLOAD_MAX_SIZE] = {0};
    uint16_t send_offset = 0;
    xiot_ota_param_t *param = NULL;

    uint8_t version_len = 0;
    version_len = data[0];
    char version[XMODEM_OTA_VERSION_MAX_LEN] = {0};
    if (version_len > len) {
        hal_log_err("Invalid argument: version_len");
        goto protocol_read_ota_start_exit;
    }
    memcpy(version, &data[1], version_len - 1);

    
    param = malloc(sizeof(xiot_ota_param_t));
    memset(param, 0x00, sizeof(xiot_ota_param_t));
    if (get_info_by_key(KV_MCU_OTA_PARAMS, (char *)param, sizeof(xiot_ota_param_t)) != HAL_ERR_OK) {
        hal_log_err("get ota param fail");
        payload[0] = READ_OTA_START_FAIL;
        send_offset = 1;
        goto protocol_read_ota_start_exit;
    }

    if (param->fireware_size < XMODEM_MCU_FIRMWARE_MAX_SIZE) {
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
    memcpy(&payload[send_offset], param->md5, strlen(param->md5));
    send_offset += strlen(param->md5);

    hal_log_info("ota start success, fireware size: %d, crc32: %u, md5: %s", param->fireware_size, param->crc32, param->md5);
    // if (uart_enter_xmodem_mode(param->fireware_path, param->fireware_size) != HAL_ERR_OK) {
    //     hal_log_err("enter xmodem mode fail");
    //     payload[0] = READ_OTA_START_FAIL;
    //     send_offset = 1;
    //     goto protocol_read_ota_start_exit;
    // }

    if (param->fireware_size < XMODEM_MCU_FIRMWARE_MAX_SIZE) {
        if (uart_enter_xmodem_mode(param->fireware_path, param->fireware_size) != HAL_ERR_OK) {
            hal_log_err("enter xmodem mode fail");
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
    {PROTOCOL_CMD_QUERY_BLE_BIND_STATUS_REQ,PROTOCOL_CMD_QUERY_BLE_BIND_STATUS_RSP, NULL,                       protocol_query_ble_bind_status  },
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
    {PROTOCOL_CMD_TIMER_SWITCH,             PROTOCOL_CMD_TIMER_SWITCH_RSP,          protocol_write_timer_switch,NULL                            },
    {PROTOCOL_CMD_RESET_NOTIFY_REQ,         PROTOCOL_CMD_RESET_NOTIFY_RSP,          protocol_reset_notify,      NULL                            },
    {PROTOCOL_CMD_NOTIFY_BLE_BIND_STATUS,   PROTOCOL_CMD_NOTIFY_BLE_BIND_STATUS_RSP,protocol_notify_ble_bind_status, NULL                       },
    {PROTOCOL_CMD_PROP_READ,                PROTOCOL_CMD_PROP_READ_RSP,             NULL,                       protocol_prop_read_rsp_cb       },
    {PROTOCOL_CMD_METHOD_WEITE,             PROTOCOL_CMD_METHOD_WRITE_RSP,          NULL,                       protocol_prop_write_rsp_cb      },
    {PROTOCOL_CMD_METHOD_INVOKE_ACTION,     PROTOCOL_CMD_METHOD_INVOKE_ACTION_RSP,  NULL,                       protocol_invoke_action_rsp_cb   },
    {PROTOCOL_CMD_REQ_PROP_NOTIFY_ALL,      PROTOCOL_CMD_REQ_PROP_NOTIFY_ALL_RSP,   NULL,                       protocol_req_notify_all_resp_cb },
    {PROTOCOL_CMD_WRITE_DIALOGUE_STATUS,    PROTOCOL_CMD_WRITE_DIALOGUE_STATUS_RSP, protocol_write_dialogue,    NULL                            },
    {PROTOCOL_CMD_TTS_SENTENCE,             PROTOCOL_CMD_TTS_SENTENCE_RSP,          protocol_write_tts_sentence,NULL                            },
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
    hal_log_debug("protocol_async_process action_id: %d, payload_len: %d", action_id, payload_len);
    int process_table_size = sizeof(protocol_msg_process_table) / sizeof(protocol_msg_process_t);
    for (int i = 0; i < process_table_size; i++) {
        if (action_id == protocol_msg_process_table[i].action_id_req) {
            if (protocol_msg_process_table[i].protocol_res) {
                protocol_msg_process_table[i].protocol_res(payload, payload_len, user_data);
            }
        }
    }
}

void protocol_request(uint16_t action_id, uint8_t *payload, uint16_t payload_len, void *user_data)
{
    hal_log_debug("protocol_request action_id: %d, payload_len: %d", action_id, payload_len);
    int process_table_size = sizeof(protocol_msg_process_table) / sizeof(protocol_msg_process_t);
    for (int i = 0; i < process_table_size; i++) {
        if (action_id == protocol_msg_process_table[i].action_id_req) {
            protocol_msg_process_table[i].protocol_req(payload, payload_len, user_data);
        }
    }
}
