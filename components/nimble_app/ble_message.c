/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <stdint.h>


#include "ble_gatt_tls.h"

#include "joyinside_log.h"
#include "joyinside_err.h"
#include "ble_message.h"

//doc: https://joyspace.jd.com/pages/oq29eA7KMnlI98xy52Pg

enum {
    BLE_MESSAGE_TYPE_ACK = 0x00,
    BLE_MESSAGE_TYPE_PROPERTY_WRITE = 0x01,
    BLE_MESSAGE_TYPE_PROPERTY_READ = 0x02,
    BLE_MESSAGE_TYPE_EVENT = 0x03,
    BLE_MESSAGE_TYPE_PROPTIY_NOTIFY = 0x04,
    BLE_MESSAGE_TYPE_PROPTIY_READ_REPLAY = 0x05,
    BLE_MESSAGE_TYPE_PROPTIY_CHANGE = 0x27,
};

struct _ble_message_global {
    int conn_id;
    property_write_request_cb write_cb;
    property_read_request_cb read_cb;
    action_in_cb    action_in_cb;
    reset_cb reset_cb;
    wifi_config_cb wifi_config_cb;

    uint8_t msgid;
    uint32_t notify_version;
    uint32_t event_version;
};

static struct _ble_message_global *____message_global = NULL;

int ble_message_reset(int conn_id)
{
    if (!____message_global) {
        ____message_global = (struct _ble_message_global *)heap_caps_malloc(sizeof(struct _ble_message_global), MALLOC_CAP_SPIRAM);
        if (!____message_global) {
            joyinside_log_err("OOM at alloc global ble message.");
            return JOYINSIDE_ERR_NO_MEM;
        }
    }
    ____message_global->conn_id = conn_id;
    ____message_global->notify_version = 1;
    ____message_global->msgid = 1;
    ____message_global->event_version = 1;

    return JOYINSIDE_OK;
}

int ble_message_send_ack(uint8_t msgid, uint8_t err)
{
    uint8_t ack[3];
    ack[0] = BLE_MESSAGE_TYPE_ACK;
    ack[1] = msgid;
    ack[2] = err;

    return jd_gatt_tls_send(____message_global->conn_id, ack, sizeof(ack));
}

static int calc_service_properties_len(struct service *s)
{
    if (!s) {
        return 0;
    }
    int i = 0, len = 2; //len = siid + piid_count
    for ( ; i < s->piid_count; i++) {
        //piid+len+value
        //uint8+uint8+N
        if (s->properties[i]) {
            len += 2;
            len += s->properties[i].len;
        }
    }

    return len;
}

static int property_data_pack(struct property *p, uint8_t *data)
{
    if (!p || !data) {
        return 0;
    }
    uint8_t *ptr = data;
    *ptr = p->piid; ptr ++;
    *ptr = p->len; ptr ++;
    memcpy(ptr, p->value, p->len);
    ptr += p->len;

    return (ptr - data);
}

//return offset
static int property_data_unpack(uint8_t *data, struct property *p)
{
    if (!data || !p) {
        return 0;
    }
    uint8_t *ptr = data;
    p->piid = *ptr; ptr ++;
    p->len = *ptr; ptr ++;
    p->value = *ptr; ptr += p->len;
    return (ptr - data);
}

static int service_data_pack(struct service *s, uint8_t *data)
{
    if (!s || !data) {
        return 0;
    }
    int i;
    uint8_t *ptr = data;
    *ptr = s->siid; ptr ++;
    *ptr = s->piid_count; ptr ++;
    for (i = 0; i < s->piid_count; i++) {
        int offset = property_data_pack(&(s->properties[i]), ptr);
        ptr += offset;
    }
    return (ptr - data);
}

static int service_data_unpack(uint8_t *data, struct service *s)
{
    if (!s || !data) {
        return 0;
    }
    uint8_t *ptr = data;
    s->siid = *ptr; ptr ++;
    s->piid_count = *ptr; ptr ++;
    s->properties = (struct property *)heap_caps_malloc(sizeof(struct property *), MALLOC_CAP_SPIRAM);
    if (!s->properties) {
        joyinside_log_err("OOM at alloc service propertis");
        return 0;
    }
    int i = 0;
    for ( ;i < s->piid_count; i++) {
        s->properties[i].piid = *ptr; ptr++;
        s->properties[i].len = *ptr; ptr ++;
        s->properties[i].value = ptr;
        ptr += s->properties[i].len;
    }

    return (ptr - data);
}

int property_notify(struct service *service)
{
    if (!service) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    int len = calc_service_properties_len(service);
    if (len <= 0) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    //msgtype(1)+msgid(1)+version(4)+data(n)
    uint8_t *buff = (uint8_t *)malloc(len + 6);
    if (!buff) {
        return JOYINSIDE_ERR_NO_MEM;
    }
    buff[0] = BLE_MESSAGE_TYPE_PROPTIY_NOTIFY;
    buff[1] = ____message_global->msgid ++;
    memcpy(&buff[2], &____message_global->notify_version, sizeof(____message_global->notify_version));
    ____message_global->notify_version ++;

    service_data_pack(service, buff+6);
    int ret = jd_gatt_tls_send(____message_global->conn_id, buff, len);
    free(buff);

    return ret;
}

int property_change(struct service *service)
{
    if (!service) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    int len = calc_service_properties_len(service);
    if (len <= 0) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    //msgtype(1)+msgid(1)+version(4)+data(n)
    uint8_t *buff = (uint8_t *)malloc(len + 6);
    if (!buff) {
        return JOYINSIDE_ERR_NO_MEM;
    }
    buff[0] = BLE_MESSAGE_TYPE_PROPTIY_CHANGE;
    buff[1] = ____message_global->msgid ++;
    memcpy(&buff[2], &____message_global->notify_version, sizeof(____message_global->notify_version));
    ____message_global->notify_version ++;
    service_data_pack(service, buff+6);

    int ret = jd_gatt_tls_send(____message_global->conn_id, buff, len);
    free(buff);

    return ret;
}

int property_read_reponse(uint8_t msgid, uint8_t siid_count, struct service *services)
{
    int i, j, len = 0;
    for (i = 0; i < siid_count; i++) {
        len += calc_service_properties_len(&(services[i]));
    }
    len += 3; //msgtype(1)+msgid(1)+siid_count(1)

    uint8_t *buff = (uint8_t *)malloc(len);
    if (!buff) {
        joyinside_log_err("OOM at alloc property read relay buffer.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    buff[0] = BLE_MESSAGE_TYPE_PROPTIY_READ_REPLAY;
    buff[1] = msgid;
    buff[2] = siid_count;
    uint8_t *ptr = &(buff[3]);
    for (i = 0; i < siid_count && ptr < (buff + len); i++) {
        int offset = service_data_pack(&services[i], ptr);
        ptr += offset;
    }
    int ret = jd_gatt_tls_send(____message_global->conn_id, buff, len);
    free(buff);

    return ret;
}


int ble_model_event(uint8_t eiid, struct service *s)
{
    if (!s) {
        joyinside_log_err("ble_model_event args err.");
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    //type(1)+msgid(1)+eiid(1)+version(4)+service_data(N)
    int len = calc_service_properties_len(s) + 7;
    uint8_t *buff = (uint8_t *)malloc(len);
    if (!buff) {
        joyinside_log_err("OOM at alloc event buff.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    buff[0] = BLE_MESSAGE_TYPE_EVENT;
    buff[1] = ____message_global->msgid ++;
    buff[2] = eiid;
    memcpy(buff+3, &____message_global->event_version, sizeof(____message_global->event_version));
    ____message_global->event_version ++;
    
    service_data_pack(s, buff+7);

    int ret = jd_gatt_tls_send(____message_global->conn_id, buff, len);
    free(buff);

    return ret;
}

/**
 * 如果action-in执行成功，action-out消息中status填0
 * 如果action-in执行出错，action-out消息中status填-1
 * 如果action-in执行需要较长的时间才能完成，可以先回复action-out消息中status填1，待执行完成后再回复status为0的消息
 * action-out消息中的runid应和action-in中的保持一致，否则云端识别不了
 * 
 */

typedef void (*action_in_cb)(uint8_t msgid, uint32_t runid, uint8_t aid,  struct service *service);
int action_out(uint8_t msgid, uint32_t runid, uint8_t aid, int8_t status, struct service *service);
{
    //type(1)+msgid(1)+runid(4)+aid(1)+status(1)+service(N)
    if (!service) {
        joyinside_log_err("ble_model_event args err.");
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    int len = 8 + calc_service_properties_len(service);
    uin8_t *buff = (uint8_t *)malloc(len);
    if (!buff) {
        joyinside_log_err("OOM at alloc event buff.");
        return JOYINSIDE_ERR_NO_MEM;
    }

}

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