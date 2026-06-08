#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "xcp_client.h"
#include "cloud.h"
#include "object_model.h"
#include "joyinside_log.h"
#include "device_timer.h"
#include "dev_info.h"
#include "version.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"

#include "wifi_manager.h"

#include "board.h"

extern bool get_audio_enable();

extern void app_get_dev_switch(uint8_t *out);
extern void app_get_power_on_state(uint8_t *out);
extern void app_get_light_brightness(uint8_t *out);
extern void app_get_light_switch(uint8_t *out);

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
    timer_prop_t *timer_prop = device_get_timer(piid);
    if (!timer_prop) {
        return;
    }
    xiot_props_t *props = (xiot_props_t *)calloc(1, sizeof(xiot_props_t));
    if (!props) {
        joyinside_log_err("malloc props failed\r\n");
        return;
    }

    if (timer_prop->is_countdown) {
        props->prop_cnt = COUNTDOWN_COMBINATION_NUM;
        props->infos = (xiot_prop_info_t *)calloc(COUNTDOWN_COMBINATION_NUM, sizeof(xiot_prop_info_t));
        if (!props->infos) {
            joyinside_log_err("malloc props->infos fail \r\n");
            goto failed;
        }
        props->vals = (xiot_prop_val_t *)calloc(COUNTDOWN_COMBINATION_NUM, sizeof(xiot_prop_val_t));
        if (!props->vals) {
            joyinside_log_err("malloc props->vals fail \r\n");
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
            joyinside_log_err("malloc props->infos fail \r\n");
            goto failed;
        }
        props->vals = (xiot_prop_val_t *)calloc(TIMER_COMBINATION_NUM, sizeof(xiot_prop_val_t));
        if (!props->vals) {
            joyinside_log_err("malloc props->vals fail \r\n");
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

void device_timer_notify(void *ctx) 
{
    int info_cnt = XIOT_PIID_TIMER_MAX - XIOT_PIID_TIMER_1 + 1;
    xiot_prop_info_t *infos = calloc(info_cnt, sizeof(xiot_prop_info_t));
    xiot_prop_val_t *vals = calloc(info_cnt, sizeof(xiot_prop_val_t));

    for (int i = 0; i < info_cnt; i++) {
        int piid = i + XIOT_PIID_TIMER_1;
        infos[i].did = global_get_did();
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

#define MODULE_PIID_COUNT 13

void device_devinfo_nitofy(void *ctx)
{
    xiot_prop_info_t *infos = heap_caps_malloc((MODULE_PIID_COUNT) * sizeof(xiot_prop_info_t), MALLOC_CAP_SPIRAM);
    if (!infos) {
        return;
    }
    xiot_prop_val_t *vals = heap_caps_malloc((MODULE_PIID_COUNT) * sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
    if (!vals) {
        free(vals);
        return;
    }
    memset(infos, 0, MODULE_PIID_COUNT * sizeof(xiot_prop_info_t));
    memset(vals, 0, MODULE_PIID_COUNT * sizeof(xiot_prop_val_t));

    infos[0].did = global_get_did();
    infos[0].siid = AC_SRV_DEV_INFO;
    infos[0].piid = AC_PROP_FIRM;
    vals[0].type = XIOT_PROPERTY_TYPE_STRING;
    vals[0].s = strdup(FIRM_VERSION);

    infos[1].did = global_get_did();
    infos[1].siid = AC_SRV_DEV_INFO;
    infos[1].piid = AC_PROP_OEM;
    vals[1].type = XIOT_PROPERTY_TYPE_STRING;
    vals[1].s = strdup(HW_OEM);

    infos[2].did = global_get_did();
    infos[2].siid = AC_SRV_DEV_INFO;
    infos[2].piid = AC_PROP_HW_VERSION;
    vals[2].type = XIOT_PROPERTY_TYPE_STRING;
    vals[2].s = strdup(HW_VERSION);

    char *ip = wifi_manager_get_ip();
    infos[3].did = global_get_did();
    infos[3].siid = AC_SRV_WIFI_CONNECTIVITY;
    infos[3].piid = AC_PIID_IPV4_ADDR;
    vals[3].type = XIOT_PROPERTY_TYPE_STRING;
    vals[3].s = ip?strdup(ip):NULL;

    char *mac = wifi_manager_get_mac();
    infos[4].did = global_get_did();
    infos[4].siid = AC_SRV_WIFI_CONNECTIVITY;
    infos[4].piid = AC_PIID_MAC_ADDR;
    vals[4].type = XIOT_PROPERTY_TYPE_STRING;
    vals[4].s = mac?strdup(mac):NULL;

    char *mask = wifi_manager_get_mask();
    infos[5].did = global_get_did();
    infos[5].siid = AC_SRV_WIFI_CONNECTIVITY;
    infos[5].piid = AC_PIID_IPV4_SUBNET_MASK;
    vals[5].type = XIOT_PROPERTY_TYPE_STRING;
    vals[5].s = mask?strdup(mask):NULL;

    infos[6].did = global_get_did();
    infos[6].siid = AC_SRV_WIFI_CONNECTIVITY;
    infos[6].piid = AC_PIID_RSSI;
    vals[6].type = XIOT_PROPERTY_TYPE_INT8;
    vals[6].u = wifi_manager_get_rssi();

    int vol = 0;
    board_get_output_volume(&vol);
    infos[7].did = global_get_did();
    infos[7].siid = AC_SRV_SPEAKER;
    infos[7].piid = AC_PIID_VOLUNE;
    vals[7].type = XIOT_PROPERTY_TYPE_UINT8;
    vals[7].u = (uint8_t)vol;

    infos[8].did = global_get_did();
    infos[8].siid = AC_SRV_SPEAKER;
    infos[8].piid = AC_PIID_AUDIO_ENABLE;
    vals[8].type = XIOT_PROPERTY_TYPE_BOOL;
    vals[8].u = get_audio_enable();

    uint8_t plug_switch = 0;
    app_get_dev_switch(&plug_switch);
    infos[9].did = global_get_did();
    infos[9].siid = AC_SRV_PLUG;
    infos[9].piid = AC_PIID_PLUG_SWITCH;
    vals[9].type = XIOT_PROPERTY_TYPE_BOOL;
    vals[9].u = plug_switch;

    uint8_t power_on_state = 0;
    app_get_power_on_state(&power_on_state);
    infos[10].did = global_get_did();
    infos[10].siid = AC_SRV_PLUG;
    infos[10].piid = AC_PIID_POWER_ON_STATE;
    vals[10].type = XIOT_PROPERTY_TYPE_UINT8;
    vals[10].u = power_on_state;

    uint8_t light_brightness = 0;
    app_get_light_brightness(&light_brightness);
    infos[11].did = global_get_did();
    infos[11].siid = AC_SRV_LIGHT;
    infos[11].piid = AC_PIID_LIGHT_BRIGHTNESS;
    vals[11].type = XIOT_PROPERTY_TYPE_UINT8;
    vals[11].u = light_brightness;

    uint8_t light_switch = 0;
    app_get_light_switch(&light_switch);
    infos[12].did = global_get_did();
    infos[12].siid = AC_SRV_LIGHT;
    infos[12].piid = AC_PIID_LIGHT_SWITCH;
    vals[12].type = XIOT_PROPERTY_TYPE_BOOL;
    vals[12].u = light_switch;

    char ids[XIOT_CLOUD_MSG_ID_STRING_SIZE] = {0};
    xcp_client_get_packet_id(ctx, ids);
    cJSON *prop_notify = xiot_property_notify_message_create(ids, infos, vals, MODULE_PIID_COUNT);
    xcp_client_send(ctx, prop_notify);
    for (int i = 0; i < MODULE_PIID_COUNT; i++) {
        cloud_property_val_release(vals + i);
    }    
    free(infos);
    free(vals);
    cJSON_Delete(prop_notify);
}

void module_propites_notify(void *ctx)
{
    device_devinfo_nitofy(ctx);

    device_timer_notify(ctx);
}
