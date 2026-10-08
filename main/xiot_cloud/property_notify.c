#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "portmacro.h"
#include "wifi_manager.h"
#include "xcp_client.h"
#include "cloud.h"
#include "object_model.h"
#include "global.h"
#include "hal_log.h"
#include "air_conditioner_timer.h"
#include "dev_info.h"
#include "version.h"
#include "xiot_protocol.h"



static inline void cloud_property_val_release(xiot_prop_val_t *val)
{
    if (val->type == XIOT_PROPERTY_TYPE_COMBINATION) {
        xiot_props_t *p = val->p;
        for (int i = 0; i < p->prop_cnt; i++) {
            xiot_prop_val_t *v = p->vals + i;
            cloud_property_val_release(v);
        }
        free(p->infos);
        free(p->vals);
        free(p);
        return;
    }

    if (val->type == XIOT_PROPERTY_TYPE_STRING)
        free(val->s);
}

void timer_prop_notify_set(int piid, xiot_prop_val_t *val)
{
    timer_prop_t *timer_prop = air_conditioner_get_timer(piid);
    if (!timer_prop) {
        return;
    }
    xiot_props_t *props = (xiot_props_t *)calloc(1, sizeof(xiot_props_t));
    if (!props) {
        hal_log_err("malloc props failed\r\n");
        return;
    }

    if (timer_prop->is_countdown) {
        props->prop_cnt = COUNTDOWN_COMBINATION_NUM;
        props->infos = (xiot_prop_info_t *)calloc(COUNTDOWN_COMBINATION_NUM, sizeof(xiot_prop_info_t));
        if (!props->infos) {
            hal_log_err("malloc props->infos fail \r\n");
            goto failed;
        }
        props->vals = (xiot_prop_val_t *)calloc(COUNTDOWN_COMBINATION_NUM, sizeof(xiot_prop_val_t));
        if (!props->vals) {
            hal_log_err("malloc props->vals fail \r\n");
            goto failed;
        }

        props->infos[TIMER_COMBINATION_TIME].piid = XIOT_PIID_TIME;
        props->vals[TIMER_COMBINATION_TIME].type = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[TIMER_COMBINATION_TIME].u = timer_prop->timestamp_sec;

        props->infos[TIMER_COMBINATION_SWITCH].piid = XIOT_PIID_SWITCH;
        props->vals[TIMER_COMBINATION_SWITCH].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[TIMER_COMBINATION_SWITCH].u = timer_prop->on_off;

        props->infos[TIMER_COMBINATION_VAL].piid = XIOT_PIID_VAL;
        props->vals[TIMER_COMBINATION_VAL].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[TIMER_COMBINATION_VAL].u = timer_prop->valid;

        props->infos[TIMER_COMBINATION_COUNTDOWN].piid = XIOT_PIID_COUNTDOWN;
        props->vals[TIMER_COMBINATION_COUNTDOWN].type = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[TIMER_COMBINATION_COUNTDOWN].u = timer_prop->countdown_sec;

        val->type = XIOT_PROPERTY_TYPE_COMBINATION;
        val->p = props;
    } else {
        
        props->prop_cnt = TIMER_COMBINATION_NUM;
        props->infos = (xiot_prop_info_t *)calloc(TIMER_COMBINATION_NUM, sizeof(xiot_prop_info_t));
        if (!props->infos) {
            hal_log_err("malloc props->infos fail \r\n");
            goto failed;
        }
        props->vals = (xiot_prop_val_t *)calloc(TIMER_COMBINATION_NUM, sizeof(xiot_prop_val_t));
        if (!props->vals) {
            hal_log_err("malloc props->vals fail \r\n");
            goto failed;
        }

        props->infos[TIMER_COMBINATION_TIME].piid = XIOT_PIID_TIME;
        props->vals[TIMER_COMBINATION_TIME].type = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[TIMER_COMBINATION_TIME].u = timer_prop->timestamp_sec;

        props->infos[TIMER_COMBINATION_SWITCH].piid = XIOT_PIID_SWITCH;
        props->vals[TIMER_COMBINATION_SWITCH].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[TIMER_COMBINATION_SWITCH].u = timer_prop->on_off;

        props->infos[TIMER_COMBINATION_VAL].piid = XIOT_PIID_VAL;
        props->vals[TIMER_COMBINATION_VAL].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[TIMER_COMBINATION_VAL].u = timer_prop->valid;

        val->type = XIOT_PROPERTY_TYPE_COMBINATION;
        val->p = props;
    }
    return;

failed:
    if (props->infos) {
        free(props->infos);
    }
    if (props->vals) {
        free(props->vals);
    }
    if (props) {
        free(props);
    }
}


void device_info_notify(void *ctx)
{
    xiot_prop_info_t infos[3] = {0};
    xiot_prop_val_t vals[3] = {0};

    infos[0].did = global_did_get();
    infos[0].siid = XIOT_SRV_DEV_INFO;
    infos[0].piid = XIOT_PROP_FIRM;
    infos[1].did = global_did_get();
    infos[1].siid = XIOT_SRV_DEV_INFO;
    infos[1].piid = XIOT_PROP_OEM;
    infos[2].did = global_did_get();
    infos[2].siid = XIOT_SRV_DEV_INFO;
    infos[2].piid = XIOT_PROP_HW_VERSION;

    vals[0].type = XIOT_PROPERTY_TYPE_STRING;
    vals[0].s = FIRM_VERSION;
    vals[1].type = XIOT_PROPERTY_TYPE_STRING;
    vals[1].s = OEM_ID;
    vals[2].type = XIOT_PROPERTY_TYPE_STRING;
    vals[2].s = HARDWARE_VERSION;

    char ids[XIOT_CLOUD_MSG_ID_STRING_SIZE] = {0};
    xcp_client_get_packet_id(ctx, ids);
    cJSON *prop_notify = xiot_property_notify_message_create(ids, infos, vals, 3);
    xcp_client_send(ctx, prop_notify);
    cJSON_Delete(prop_notify);
}

void device_timer_notify(void *ctx) 
{
    int info_cnt = XIOT_PIID_TIMER_MAX - XIOT_PIID_TIMER_1 + 1;
    xiot_prop_info_t *infos = calloc(info_cnt, sizeof(xiot_prop_info_t));
    xiot_prop_val_t *vals = calloc(info_cnt, sizeof(xiot_prop_val_t));

    for (int i = 0; i < info_cnt; i++) {
        int piid = i + XIOT_PIID_TIMER_1;
        infos[i].did = global_did_get();
        infos[i].siid = XIOT_SRV_TIMER;
        infos[i].piid = piid;
        if (piid == XIOT_PIID_TIMER_MAX) {
            infos[i].piid = XIOT_PIID_COUNTDOWN_TIMER;            
        }
        timer_prop_notify_set(piid, vals + i);
    }

    char ids[XIOT_CLOUD_MSG_ID_STRING_SIZE] = {0};
    xcp_client_get_packet_id(ctx, ids);
    cJSON *prop_notify = xiot_property_notify_message_create(ids, infos, vals, info_cnt);
    xcp_client_send(ctx, prop_notify);
    for (int i = 0; i < info_cnt; i++) {
        cloud_property_val_release(vals + i);
    }    
    free(infos);
    free(vals);
    cJSON_Delete(prop_notify);
}

void device_wifi_info_notify(void *ctx)
{
    xiot_prop_info_t infos[4] = {0};
    xiot_prop_val_t vals[4] = {0};

    char ip[32] = {0};
    char mask[32] = {0};
    char mac[32] = {0};
    int rssi = 0;
    int count = 0;

    wifi_manager_get_ip(ip, sizeof(ip) / sizeof(char));
    wifi_manager_get_netmask(mask, sizeof(mask) / sizeof(char));
    wifi_manager_get_mac(mac, sizeof(mac) / sizeof(char));
    rssi = wifi_manager_get_rssi();

    infos[count].did = global_did_get();
    infos[count].siid = XIOT_SRV_WIFI_CONNECTIVITY;
    infos[count].piid = XIOT_PIID_IPV4_ADDR;
    vals[count].type = XIOT_PROPERTY_TYPE_STRING;
    vals[count].s = strdup(ip);
    count++;

    infos[count].did = global_did_get();
    infos[count].siid = XIOT_SRV_WIFI_CONNECTIVITY;
    infos[count].piid = XIOT_PIID_IPV4_SUBNET_MASK;
    vals[count].type = XIOT_PROPERTY_TYPE_STRING;
    vals[count].s = strdup(mask);
    count++;

    infos[count].did = global_did_get();
    infos[count].siid = XIOT_SRV_WIFI_CONNECTIVITY;
    infos[count].piid = XIOT_PIID_MAC_ADDR;
    vals[count].type = XIOT_PROPERTY_TYPE_STRING;
    vals[count].s = strdup(mac);
    count++;

    infos[count].did = global_did_get();
    infos[count].siid = XIOT_SRV_WIFI_CONNECTIVITY;
    infos[count].piid = XIOT_PIID_RSSI;
    vals[count].type = XIOT_PROPERTY_TYPE_INT8;
    vals[count].i = rssi;
    count++;

    char ids[XIOT_CLOUD_MSG_ID_STRING_SIZE] = {0};
    xcp_client_get_packet_id(ctx, ids);
    cJSON *prop_notify = xiot_property_notify_message_create(ids, infos, vals, count);
    xcp_client_send(ctx, prop_notify);
    for (int i = 0; i < count; i++) {
        cloud_property_val_release(vals + i);
    }
    cJSON_Delete(prop_notify);
}