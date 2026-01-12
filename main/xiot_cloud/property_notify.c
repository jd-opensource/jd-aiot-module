#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xcp_client.h"
#include "cloud.h"
#include "object_model.h"
#include "ac_protocol.h"
#include "global.h"
#include "hal_log.h"
#include "air_conditioner_timer.h"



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

static void device_prop_read_val(int piid, xiot_prop_val_t *val)
{
    switch (piid) {
    case AC_PIID_POWER:
        ac_get_prop_value(AC_CMD_POWER, val);
        break;
    case AC_PIID_MODE:
        ac_get_prop_value(AC_CMD_MODE, val);
        break;
    case AC_PIID_TARGET_TEMP:
        ac_get_prop_value(AC_CMD_TARGET_TEMP, val);
        break;
    case AC_PIID_FAN_LEVEL:
        ac_get_prop_value(AC_CMD_FAN_LEVEL, val);
        break;
    case AC_PIID_FAN_HORI:
        ac_get_prop_value(AC_CMD_SWING_HORIZONTAL, val);
        break;
    case AC_PIID_FAN_VERT:
        ac_get_prop_value(AC_CMD_SWING_VERTICAL, val);
        break;
    case AC_PIID_STRONG:
        ac_get_prop_value(AC_CMD_STRONG_MODE, val);
        break;
    case AC_PIID_SLEEP:
        ac_get_prop_value(AC_CMD_SLEEP, val);
        break;
    case AC_PIID_ECO:
        ac_get_prop_value(AC_CMD_ECO_MODE, val);
        break;
    case AC_PIID_CLEAN:
        ac_get_prop_value(AC_CMD_HEALTH_MODE, val);
        break;
    case AC_PIID_HEAT:
        ac_get_prop_value(AC_CMD_AUXILIARY_HEAT, val);
        break;
    case AC_PIID_DIGITAL_DISPLAY:
        ac_get_prop_value(AC_CMD_DISPLAY, val);
        break;
    case AC_PIID_EXCEPTION:
        val->u = 0;
        val->type = XIOT_PROPERTY_TYPE_UINT16;
        break;
    default:
        break;    
    }
}
/**
 * @brief start propertys notify
 * 
 * @param client 
 * @param id 
 * @param read_prop_params 
 */
#define PROP_AC_NOTIFY_SIZE_MAX     12
void device_prop_air_conditioner_notify(void *ctx, void *user_data)
{
    xiot_prop_info_t *infos = calloc(PROP_AC_NOTIFY_SIZE_MAX, sizeof(xiot_prop_info_t));
    xiot_prop_val_t *vals = calloc(PROP_AC_NOTIFY_SIZE_MAX, sizeof(xiot_prop_val_t));
    for (int i = 0; i < PROP_AC_NOTIFY_SIZE_MAX; i++) {
        infos[i].did = global_did_get();
        infos[i].siid = AC_SRV_CONTROL;
        infos[i].piid = i + 1;
        device_prop_read_val(infos[i].piid, &vals[i]);
    }
    char ids[XIOT_CLOUD_MSG_ID_STRING_SIZE];
    xcp_client_get_packet_id(ctx, ids);
    cJSON *prop_notify = xiot_property_notify_message_create(ids, infos, vals, PROP_AC_NOTIFY_SIZE_MAX);
    xcp_client_send(ctx, prop_notify);
    for (int i = 0; i < PROP_AC_NOTIFY_SIZE_MAX; i++) {
        cloud_property_val_release(vals + i);
    }
    
    free(infos);
    free(vals);
    cJSON_Delete(prop_notify);
}

void device_info_notify(void *ctx)
{
    xiot_prop_info_t infos[3] = {0};
    xiot_prop_val_t vals[3] = {0};

    infos[0].did = global_did_get();
    infos[0].siid = AC_SRV_DEV_INFO;
    infos[0].piid = AC_PROP_FIRM;
    infos[1].did = global_did_get();
    infos[1].siid = AC_SRV_DEV_INFO;
    infos[1].piid = AC_PROP_OEM;
    infos[2].did = global_did_get();
    infos[2].siid = AC_SRV_DEV_INFO;
    infos[2].piid = AC_PROP_HW_VERSION;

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

static void timer_prop_notify(int piid, xiot_prop_val_t *val)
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

        props->infos[TIMER_COMBINATION_TIME].piid = AC_PIID_TIME;
        props->vals[TIMER_COMBINATION_TIME].type = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[TIMER_COMBINATION_TIME].u = timer_prop->timestamp_sec;

        props->infos[TIMER_COMBINATION_SWITCH].piid = AC_PIID_SWITCH;
        props->vals[TIMER_COMBINATION_SWITCH].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[TIMER_COMBINATION_SWITCH].u = timer_prop->on_off;

        props->infos[TIMER_COMBINATION_VAL].piid = AC_PIID_VAL;
        props->vals[TIMER_COMBINATION_VAL].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[TIMER_COMBINATION_VAL].u = timer_prop->valid;

        props->infos[TIMER_COMBINATION_COUNTDOWN].piid = AC_PIID_COUNTDOWN;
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

        props->infos[TIMER_COMBINATION_TIME].piid = AC_PIID_TIME;
        props->vals[TIMER_COMBINATION_TIME].type = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[TIMER_COMBINATION_TIME].u = timer_prop->timestamp_sec;

        props->infos[TIMER_COMBINATION_SWITCH].piid = AC_PIID_SWITCH;
        props->vals[TIMER_COMBINATION_SWITCH].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[TIMER_COMBINATION_SWITCH].u = timer_prop->on_off;

        props->infos[TIMER_COMBINATION_VAL].piid = AC_PIID_VAL;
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

void device_timer_notify(void *ctx) 
{
    int info_cnt = AC_PIID_TIMER_MAX - AC_PIID_TIMER_1 + 1;
    xiot_prop_info_t *infos = calloc(info_cnt, sizeof(xiot_prop_info_t));
    xiot_prop_val_t *vals = calloc(info_cnt, sizeof(xiot_prop_val_t));

    for (int i = 0; i < info_cnt; i++) {
        int piid = i + AC_PIID_TIMER_1;
        infos[i].did = global_did_get();
        infos[i].siid = AC_SRV_TIMER;
        infos[i].piid = piid;
        if (piid == AC_PIID_TIMER_MAX) {
            infos[i].piid = AC_PIID_COUNTDOWN_TIMER;            
        }
        timer_prop_notify(piid, vals + i);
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