/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <string.h>
#include "dev_info.h"
#include "joyinside_kv.h"
#include "joyinside_log.h"
#include "object_model.h"
#include "timer_scheduler.h"
#include "device_timer.h"
#include "cloud.h"
// #include "global.h"
#include "protocol.h"

#include "joyinside_global.h"

#define TIMER_DEFAULT_NAME      "timer"

static timer_prop_t timer_props[TIMER_PROP_MAX_NUM] = {0};


int set_timer_props(void)
{
    return joyinside_kv_set(JOYINSIDE_KV_TIMER_CONFIG, timer_props, sizeof(timer_prop_t) * TIMER_PROP_MAX_NUM);
}

static void device_timer_cb(void *user_data)
{
    if (user_data == NULL) {
        joyinside_log_err("timer callbakc user_data is null");
    }
    timer_prop_t *timer_p = (timer_prop_t *)user_data;

    uint8_t payload = (uint8_t)timer_p->on_off;
    protocol_request(PROTOCOL_CMD_TIMER_SWITCH, &payload, 1, NULL);

    timer_p->valid = false;
    set_timer_props();

    xiot_props_t *props = (xiot_props_t *)calloc(1, sizeof(xiot_props_t));
    if (!props) {
        joyinside_log_err("malloc props failed\r\n");
        return;
    }
    props->infos = (xiot_prop_info_t *)calloc(4, sizeof(xiot_prop_info_t));
    if (!props->infos) {
        joyinside_log_err("malloc props->infos fail \r\n");
        free(props);
        return;
    }
    props->vals = (xiot_prop_val_t *)calloc(4, sizeof(xiot_prop_val_t));
    if (!props->vals) {
        joyinside_log_err("malloc props->vals fail \r\n");
        free(props->infos);
        free(props);
        return;
    }

    if (timer_p->is_countdown) {
        props->prop_cnt = 4;
        
        props->infos[0].piid = SRV_TIMER_PROP_TIME_ID;
        props->vals[0].type = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[0].u = timer_p->timestamp_sec;

        props->infos[1].piid = SRV_TIMER_PROP_SWITCH_ID;
        props->vals[1].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[1].u = timer_p->on_off;

        props->infos[2].piid = SRV_TIMER_PROP_ENABLE_ID;
        props->vals[2].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[2].u = timer_p->valid;
        
        props->infos[3].piid = SRV_TIMER_PROP_COUNTDOWN_ID;
        props->vals[3].type = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[3].u = timer_p->countdown_sec;
    } else {
        props->prop_cnt = 3;

        props->infos[0].piid = SRV_TIMER_PROP_TIME_ID;
        props->vals[0].type = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[0].u = timer_p->timestamp_sec;

        props->infos[1].piid = SRV_TIMER_PROP_SWITCH_ID;
        props->vals[1].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[1].u = timer_p->on_off;

        props->infos[2].piid = SRV_TIMER_PROP_ENABLE_ID;
        props->vals[2].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[2].u = timer_p->valid;
    }
    char ids[XIOT_CLOUD_MSG_ID_STRING_SIZE] = {0};
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    xiot_prop_info_t xiot_info  = {0};
    xiot_info.did = did_get()?did_get():"@@@@@@@@";
    xiot_info.siid = SRV_TIMER_ID;
    xiot_info.piid = timer_p->piid;

    xiot_prop_val_t xiot_val = {0};
    xiot_val.type = XIOT_PROPERTY_TYPE_COMBINATION;
    xiot_val.p = props;

    cJSON *prop_change = xiot_property_change_message_create(ids, &xiot_info, &xiot_val, 1);
    xcp_client_send(get_xcp_client_ctx(), prop_change);

    free(xiot_val.p->infos);
    free(xiot_val.p->vals);
    free(xiot_val.p);

    cJSON_Delete(prop_change);
}

int get_timer_props(void)
{
    int len = sizeof(timer_prop_t) * TIMER_PROP_MAX_NUM;
    int ret = joyinside_kv_get(JOYINSIDE_KV_TIMER_CONFIG, timer_props, (int *)&len);
    if (ret != ESP_OK) {
        memset(timer_props, 0, sizeof(timer_prop_t) * TIMER_PROP_MAX_NUM);
        return ret;
    }

    timer_task_t *task = NULL;
    for (int i = 0; i < TIMER_PROP_MAX_NUM; i++) {
        // delete_oneshot_task(timer_props[i].timer_id);
        if (timer_props[i].valid) {
            task = create_oneshot_task_timestamp(TIMER_DEFAULT_NAME, timer_props[i].timestamp_sec, device_timer_cb, &timer_props[i]);
        }
        if (task) {
            timer_props[i].timer_id = task->id;
        } else {
            timer_props[i].timer_id = 0;
        }
    }

    return ret;
}

int timer_props_reset(void)
{
    int ret = joyinside_kv_del(JOYINSIDE_KV_TIMER_CONFIG);
    if (ret != ESP_OK) {
        joyinside_log_warn("delete timer props failed");
    }
    memset(timer_props, 0, sizeof(timer_prop_t) * TIMER_PROP_MAX_NUM);
    return ret;
}

int device_set_timer(uint32_t piid, uint32_t timestamp, uint32_t countdown_sec, bool on_off, bool valid)
{
    timer_task_t *task = NULL;
    if (piid == SRV_TIMER_PROP_COUNTDOWN_TIMER_ID) {
        delete_oneshot_task(timer_props[TIMER_PROP_MAX_NUM - 1].timer_id);
        timer_props[TIMER_PROP_MAX_NUM - 1].is_countdown = true;
        timer_props[TIMER_PROP_MAX_NUM - 1].timestamp_sec = timestamp;
        timer_props[TIMER_PROP_MAX_NUM - 1].countdown_sec = countdown_sec;
        timer_props[TIMER_PROP_MAX_NUM - 1].on_off = on_off;
        timer_props[TIMER_PROP_MAX_NUM - 1].valid = valid;
        timer_props[TIMER_PROP_MAX_NUM - 1].piid = piid;
        if (valid) {
            // task = create_oneshot_task_delay(TIMER_DEFAULT_NAME, countdown_sec, device_timer_cb, timer);
            task = create_oneshot_task_timestamp(TIMER_DEFAULT_NAME, timestamp, device_timer_cb, &timer_props[TIMER_PROP_MAX_NUM - 1]);
            if (!task) return -1;
        }
        if (task) {
            timer_props[TIMER_PROP_MAX_NUM - 1].timer_id = task->id;
        } else {
            timer_props[TIMER_PROP_MAX_NUM - 1].timer_id = 0;
        }
    } else {
        int index = piid - SRV_TIMER_PROP_TIMER_1_ID;
        delete_oneshot_task(timer_props[index].timer_id);
        timer_props[index].is_countdown = false;
        timer_props[index].timestamp_sec = timestamp;
        timer_props[index].countdown_sec = countdown_sec;
        timer_props[index].on_off = on_off;
        timer_props[index].valid = valid;
        timer_props[index].piid = piid;
        if (valid) {
            task = create_oneshot_task_timestamp(TIMER_DEFAULT_NAME, timestamp, device_timer_cb, &timer_props[index]);
            if (!task) return -1; 
        } 
        if (task) {
            timer_props[index].timer_id = task->id;
        } else {
            timer_props[index].timer_id = 0;
        }
    }
    int ret = set_timer_props();
    if (ret == ESP_OK) {
        joyinside_log_debug("save timer props success");
    } else {
        joyinside_log_err("save timer props failed");
    }

    return 0;
}

timer_prop_t *device_get_timer(uint32_t piid)
{
    if ((piid <= SRV_TIMER_PROP_TIMER_24_ID) && (piid >= SRV_TIMER_PROP_TIMER_1_ID)) {
        return &timer_props[piid - SRV_TIMER_PROP_TIMER_1_ID];
    } else if (piid == SRV_TIMER_PROP_COUNTDOWN_TIMER_ID) {
        return &timer_props[TIMER_PROP_MAX_NUM - 1];
    } else {
        return NULL;
    }
}

esp_err_t device_timer_init(void)
{
    // esp_err_t err = timer_manager_init_evloop();
    esp_err_t err = timer_manager_init();
    if (err != ESP_OK) {
        return err;
    }
    err = get_timer_props();
    if (err != ESP_OK) {
        joyinside_log_err("get timer props failed");
    }
    return err;
}

