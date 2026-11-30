/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef _BLE_MESSAGE_H
#define _BLE_MESSAGE_H

#include <stdint.h>

int ble_message_reset(int conn_id);

int ble_message_send_ack(uint8_t msgid, uint8_t errcode);
//model message

struct property {
    uint8_t piid;
    uint8_t len;
    void *value;
};

struct service {
    uint8_t siid;
    uint8_t piid_count;
    struct property *properties;
};


typedef void (* property_write_request_cb)(void *usr_ptr, uint8_t msgid, uint8_t siid_count, struct service *services);
typedef void (* property_read_request_cb)(void *usr_ptr, uint8_t msgid, uint8_t siid_count, struct service *services);
int property_notify(struct service *service);
int property_change(struct service *service);
int property_read_reponse(uint8_t msgid, uint8_t siid_count, struct service *services);


int ble_model_event(uint8_t eiid, struct service *s);

/**
 * 如果action-in执行成功，action-out消息中status填0
 * 如果action-in执行出错，action-out消息中status填-1
 * 如果action-in执行需要较长的时间才能完成，可以先回复action-out消息中status填1，待执行完成后再回复status为0的消息
 * action-out消息中的runid应和action-in中的保持一致，否则云端识别不了
 * 
 */

typedef void (*action_in_cb)(uint8_t msgid, uint8_t aid, uint32_t runid, struct service *services);
int action_out(uint8_t msgid, uint8_t aid, uint32_t runid, int8_t status, struct service *services);

//configure message

typedef void (*reset_cb)(uint8_t msgid, uint8_t reset_flag);

/*
int time_sync_request();
typedef void (*time_sync_data_cb)(uint32_t tiemsatmp, int16_t timezone);
*/

typedef void (*wifi_config_cb)(uint8_t ssid_len, uint8_t *siid, 
                            uint8_t psk_len, uint8_t *psk,
                            uint8_t server_len, uint8_t *server,
                            uint8_t timestamp_len, uint8_t *timestamp);

int ble_message_register_model_callback(
        property_write_request_cb write_cb,
        property_read_request_cb read_cb,
        action_in_cb    action_in_cb
);

int ble_register_config_callback(
    reset_cb reset_cb,
    wifi_config_cb wifi_config_cb
);

ble_property_write(void *up, void *data, int len)
{
    
}

#endif