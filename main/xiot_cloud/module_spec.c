#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "joyinside_err.h"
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

#include "joyinside_global.h"

#include "cron_alarm.h"

#include "protocol.h"

static int64_t prop_val_to_int(const xiot_prop_val_t *val)
{
    if (!val) return 0;
    switch (val->type) {
    case XIOT_PROPERTY_TYPE_BOOL:
    case XIOT_PROPERTY_TYPE_UINT8:
    case XIOT_PROPERTY_TYPE_UINT16:
    case XIOT_PROPERTY_TYPE_UINT32:
        return (int64_t)val->u;
    case XIOT_PROPERTY_TYPE_INT8:
    case XIOT_PROPERTY_TYPE_INT16:
    case XIOT_PROPERTY_TYPE_INT32:
        return (int64_t)val->i;
    case XIOT_PROPERTY_TYPE_FLOAT:
    case XIOT_PROPERTY_TYPE_NUMBER:
        return (int64_t)val->f;
    default:
        return 0;
    }
}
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

static void service_timer_prop_val_set(int piid, xiot_prop_val_t *val)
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
    
    props->infos = (xiot_prop_info_t *)calloc(4, sizeof(xiot_prop_info_t));
    if (!props->infos) {
        joyinside_log_err("malloc props->infos fail \r\n");
        goto failed;
    }
    props->vals = (xiot_prop_val_t *)calloc(4, sizeof(xiot_prop_val_t));
    if (!props->vals) {
        joyinside_log_err("malloc props->vals fail \r\n");
        goto failed;
    }

    if (timer_prop->is_countdown) {
        props->prop_cnt = 4;

        props->infos[0].piid = SRV_TIMER_PROP_TIME_ID;
        props->vals[0].type = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[0].u = timer_prop->timestamp_sec;

        props->infos[1].piid = SRV_TIMER_PROP_SWITCH_ID;
        props->vals[1].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[1].u = timer_prop->on_off;

        props->infos[2].piid = SRV_TIMER_PROP_ENABLE_ID;
        props->vals[2].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[2].u = timer_prop->valid;

        props->infos[3].piid = SRV_TIMER_PROP_COUNTDOWN_ID;
        props->vals[3].type = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[3].u = timer_prop->countdown_sec;
    } else {
        props->prop_cnt = 3;

        props->infos[0].piid = SRV_TIMER_PROP_TIME_ID;
        props->vals[0].type = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[0].u = timer_prop->timestamp_sec;

        props->infos[1].piid = SRV_TIMER_PROP_SWITCH_ID;
        props->vals[1].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[1].u = timer_prop->on_off;

        props->infos[2].piid = SRV_TIMER_PROP_ENABLE_ID;
        props->vals[2].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[2].u = timer_prop->valid;        
    }
    val->type = XIOT_PROPERTY_TYPE_COMBINATION;
    val->p = props;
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

void service_timer_notify() 
{
    int info_cnt = SRV_TIMER_PROP_TIMER_24_ID - SRV_TIMER_PROP_TIMER_1_ID + 1;
    xiot_prop_info_t *infos = calloc(info_cnt, sizeof(xiot_prop_info_t));
    xiot_prop_val_t *vals = calloc(info_cnt, sizeof(xiot_prop_val_t));

    for (int i = 0; i < info_cnt; i++) {
        infos[i].did = did_get()?did_get():"@@@@@@@@";
        infos[i].siid = SRV_TIMER_ID;
        infos[i].piid = i + SRV_TIMER_PROP_TIMER_1_ID;
        if (i == (info_cnt-1)) {
            infos[i].piid = SRV_TIMER_PROP_COUNTDOWN_TIMER_ID;            
        }
        service_timer_prop_val_set(infos[i].piid, vals + i);
    }  

    char ids[XIOT_CLOUD_MSG_ID_STRING_SIZE] = {0};
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_notify = xiot_property_notify_message_create(ids, infos, vals, info_cnt);
    xcp_client_send(get_xcp_client_ctx(), prop_notify);
    for (int i = 0; i < info_cnt; i++) {
        cloud_property_val_release(vals + i);
    }    
    free(infos);
    free(vals);
    cJSON_Delete(prop_notify);
}

void service_timer_change(int prop_count, int piids[]) 
{
    if (prop_count <= 0) {
        return;
    }
    xiot_prop_info_t *infos = calloc(prop_count, sizeof(xiot_prop_info_t));
    if (!infos) {
        return;
    }
    xiot_prop_val_t *vals = calloc(prop_count, sizeof(xiot_prop_val_t));
    if (!vals) {
        free(infos);
        return;
    }

    for (int i = 0; i < prop_count; i++) {
        infos[i].did = did_get()?did_get():"@@@@@@@@";
        infos[i].siid = SRV_TIMER_ID;
        infos[i].piid = piids[i];
        service_timer_prop_val_set(infos[i].piid, vals + i);
    }  

    char ids[XIOT_CLOUD_MSG_ID_STRING_SIZE] = {0};
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_notify = xiot_property_change_message_create(ids, infos, vals, prop_count);
    xcp_client_send(get_xcp_client_ctx(), prop_notify);
    for (int i = 0; i < prop_count; i++) {
        cloud_property_val_release(vals + i);
    }    
    free(infos);
    free(vals);
    cJSON_Delete(prop_notify);
}

void service_timer_read(int piid, xiot_prop_result_t *result)
{
    timer_prop_t *timer_prop = device_get_timer(piid);
    if (!timer_prop) {
        goto failed;
    }
    xiot_props_t *props = (xiot_props_t *)calloc(1, sizeof(xiot_props_t));
    if (!props) {
        joyinside_log_err("malloc props failed\r\n");
        goto failed;
    }
    props->infos = (xiot_prop_info_t *)calloc(4, sizeof(xiot_prop_info_t));
    if (!props->infos) {
        joyinside_log_err("malloc props->infos fail \r\n");
        free(props);
        goto failed;
    }
    props->vals = (xiot_prop_val_t *)calloc(4, sizeof(xiot_prop_val_t));
    if (!props->vals) {
        joyinside_log_err("malloc props->vals fail \r\n");
        free(props->infos);
        free(props);
        goto failed;
    }

    if (timer_prop->is_countdown) {
        props->prop_cnt = 4;

        props->infos[0].siid = SRV_TIMER_ID;
        props->infos[0].piid = SRV_TIMER_PROP_TIME_ID;
        props->vals[0].type = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[0].u = timer_prop->timestamp_sec;

        props->infos[1].siid = SRV_TIMER_ID;
        props->infos[1].piid = SRV_TIMER_PROP_SWITCH_ID;
        props->vals[1].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[1].u = timer_prop->on_off;

        props->infos[2].siid = SRV_TIMER_ID;
        props->infos[2].piid = SRV_TIMER_PROP_ENABLE_ID;
        props->vals[2].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[2].u = timer_prop->valid;

        props->infos[3].siid = SRV_TIMER_ID;
        props->infos[3].piid = SRV_TIMER_PROP_COUNTDOWN_ID;
        props->vals[3].type = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[3].u = timer_prop->countdown_sec;

    } else {
        props->prop_cnt = 3;
        props->infos[0].siid = SRV_TIMER_ID;
        props->infos[0].piid = SRV_TIMER_PROP_TIME_ID;
        props->vals[0].type = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[0].u = timer_prop->timestamp_sec;

        props->infos[1].siid = SRV_TIMER_ID;
        props->infos[1].piid = SRV_TIMER_PROP_SWITCH_ID;
        props->vals[1].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[1].u = timer_prop->on_off;

        props->infos[2].siid = SRV_TIMER_ID;
        props->infos[2].piid = SRV_TIMER_PROP_ENABLE_ID;
        props->vals[2].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[2].u = timer_prop->valid;
    }

    result->val.type = XIOT_PROPERTY_TYPE_COMBINATION;
    result->val.p = props;
    return;

failed:
    result->status = -1;
    result->description = "timer get failed";

    return;
}

#define TIMER_DEFAULT_NAME      "timer"
static void timer_combination_write(int piid, xiot_props_t *props)
{
    uint32_t timestamp_sec = 0;
    bool on_off = false;
    bool valid = false;
    uint32_t countdown_sec = 0;

    joyinside_log_debug("prop_cnt: %d", props->prop_cnt);
    for (int i = 0; i < props->prop_cnt; i++) {
        xiot_prop_info_t *info = props->infos + i;
        xiot_prop_val_t *val = props->vals + i;
        if (info->piid == SRV_TIMER_PROP_TIME_ID) {
            if (val->type == XIOT_PROPERTY_TYPE_INT32) {
                joyinside_log_info("piid on val-type(%d) not uint32_t: %i", val->type, val->i);
                timestamp_sec = val->i;
            }
        } else if (info->piid == SRV_TIMER_PROP_SWITCH_ID) {
            if (val->type == XIOT_PROPERTY_TYPE_BOOL) {
                joyinside_log_info("piid on val-type(%d) not bool: %d", val->type, val->u);
                on_off = val->u;
            }
        } else if (info->piid == SRV_TIMER_PROP_ENABLE_ID) {
            if (val->type == XIOT_PROPERTY_TYPE_BOOL) {
                joyinside_log_info("piid on val-type(%d) not bool: %d", val->type, val->u);
                valid = val->u;
            }
        } else if (info->piid == SRV_TIMER_PROP_COUNTDOWN_ID) {
            if (val->type == XIOT_PROPERTY_TYPE_INT32) {
                joyinside_log_info("piid on val-type(%d) not uint32_t: %i", val->type, val->i);
                countdown_sec = val->i;
            }
        }
    }
    joyinside_log_info("timestamp_sec: %d, on_off: %d, valid: %d, countdown_sec: %d", timestamp_sec, on_off, valid, countdown_sec);
    device_set_timer(piid, timestamp_sec, countdown_sec, on_off, valid);
}

void service_timer_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)
{
    if ((piid == SRV_TIMER_PROP_COUNTDOWN_TIMER_ID) || 
        (piid >= SRV_TIMER_PROP_TIMER_1_ID && piid <= SRV_TIMER_PROP_TIMER_24_ID)) {
        if (val->type != XIOT_PROPERTY_TYPE_COMBINATION) {
            result->status = -1;
            result->description = "property type error";
            return;
        } else {
            xiot_props_t *props = val->p;
            timer_combination_write(piid, props);           
        }
    } else {
        result->status = -1;
        result->description = "ssid not support";
        return;
    }

    #if 0
    char xid[XIOT_CLOUD_MSG_ID_STRING_SIZE] = {0x00};
    xcp_client_get_packet_id(get_xcp_client_ctx(), xid);
    xiot_prop_info_t info;
    info.siid = siid;
    info.piid = piid;
    info.did = did_get()?did_get():"@@@@@@@@";

    cJSON *prop_report = xiot_property_change_message_create(xid, &info, val, 1);
    xcp_client_send(get_xcp_client_ctx(), prop_report);
    cJSON_Delete(prop_report);
    #endif
}

void service_devinfo_notify()
{
    int devinfo_prop_count = 3;
    xiot_prop_info_t *infos = heap_caps_malloc((devinfo_prop_count) * sizeof(xiot_prop_info_t), MALLOC_CAP_SPIRAM);
    if (!infos) {
        return;
    }
    xiot_prop_val_t *vals = heap_caps_malloc((devinfo_prop_count) * sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
    if (!vals) {
        free(infos);
        return;
    }
    memset(infos, 0, devinfo_prop_count * sizeof(xiot_prop_info_t));
    memset(vals, 0, devinfo_prop_count * sizeof(xiot_prop_val_t));

    int count = 0, i;

    infos[count].piid = SRV_DEVINFO_PROP_FIRM_ID;   
    vals[count].type = XIOT_PROPERTY_TYPE_STRING;
    vals[count].s = strdup(FIRM_VERSION);
    count++;

    infos[count].piid = SRV_DEVINFO_PROP_OEM_ID;
    vals[count].type = XIOT_PROPERTY_TYPE_STRING;
    vals[count].s = strdup(HW_OEM);
    count++;

    
    infos[count].piid = SRV_DEVINFO_PROP_HW_VERSION_ID;
    vals[count].type = XIOT_PROPERTY_TYPE_STRING;
    vals[count].s = strdup(HW_VERSION);
    count++;

    for (i = 0; i < count; i++) {
        infos[i].did = did_get()?did_get():"@@@@@@@@";
        infos[i].siid = SRV_DEVINFO_ID;
    }

    char ids[XIOT_CLOUD_MSG_ID_STRING_SIZE] = {0};
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_notify = xiot_property_notify_message_create(ids, infos, vals, count);
    xcp_client_send(get_xcp_client_ctx(), prop_notify);
    for (i = 0; i < count; i++) {
        cloud_property_val_release(vals + i);
    }    
    free(infos);
    free(vals);
    cJSON_Delete(prop_notify);
}

void service_devinfo_read(int piid, xiot_prop_result_t *result)
{
    result->status = 0;
    result->description = "OK";

    switch(piid) {
        case SRV_DEVINFO_PROP_FIRM_ID:
            result->val.type = XIOT_PROPERTY_TYPE_STRING;
            result->val.s = strdup(FIRM_VERSION);
            break;
        case SRV_DEVINFO_PROP_OEM_ID:
            result->val.type = XIOT_PROPERTY_TYPE_STRING;
            result->val.s = strdup(HW_OEM);
            break;
        case SRV_DEVINFO_PROP_HW_VERSION_ID:
            result->val.type = XIOT_PROPERTY_TYPE_STRING;
            result->val.s = strdup(HW_VERSION);
            break;
        default:
            result->status = -1;
            result->description = "Not support the property.";
    }
}

void service_wifi_notify()
{
    int wifi_porp_count = 4;

    xiot_prop_info_t *infos = heap_caps_malloc((wifi_porp_count) * sizeof(xiot_prop_info_t), MALLOC_CAP_SPIRAM);
    if (!infos) {
        return;
    }
    xiot_prop_val_t *vals = heap_caps_malloc((wifi_porp_count) * sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
    if (!vals) {
        free(infos);
        return;
    }
    memset(infos, 0, wifi_porp_count * sizeof(xiot_prop_info_t));
    memset(vals, 0, wifi_porp_count * sizeof(xiot_prop_val_t));

    int count = 0;

    char *ip = wifi_manager_get_ip();
    infos[count].did = did_get()?did_get():"@@@@@@@@";
    infos[count].siid = SRV_WIFI_ID; 
    infos[count].piid = SRV_WIFI_PROP_IPV4_ADDR_ID;
    vals[count].type = XIOT_PROPERTY_TYPE_STRING;
    vals[count].s = ip?strdup(ip):NULL;
    count++;

    char *mac = wifi_manager_get_mac();
    infos[count].did = did_get()?did_get():"@@@@@@@@";
    infos[count].siid = SRV_WIFI_ID;
    infos[count].piid = SRV_WIFI_PROP_MAC_ID;
    vals[count].type = XIOT_PROPERTY_TYPE_STRING;
    vals[count].s = mac?strdup(mac):NULL;
    count++;

    char *mask = wifi_manager_get_mask();
    infos[count].did = did_get()?did_get():"@@@@@@@@";
    infos[count].siid = SRV_WIFI_ID;
    infos[count].piid = SRV_WIFI_PROP_IPV4_MASK_ID;
    vals[count].type = XIOT_PROPERTY_TYPE_STRING;
    vals[count].s = mask?strdup(mask):NULL;
    count++;

    infos[count].did = did_get()?did_get():"@@@@@@@@";
    infos[count].siid = SRV_WIFI_ID;
    infos[count].piid = SRV_WIFI_PROP_RSSI_ID;
    vals[count].type = XIOT_PROPERTY_TYPE_INT8;
    vals[count].u = wifi_manager_get_rssi();
    count++;

    char ids[XIOT_CLOUD_MSG_ID_STRING_SIZE] = {0};
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_notify = xiot_property_notify_message_create(ids, infos, vals, count);
    xcp_client_send(get_xcp_client_ctx(), prop_notify);
    for (int i = 0; i < count; i++) {
        cloud_property_val_release(vals + i);
    }    
    free(infos);
    free(vals);
    cJSON_Delete(prop_notify);
}

void service_wifi_read(int piid, xiot_prop_result_t *result)
{
    result->status = 0;
    result->description = "OK";
    switch(piid) {
        case SRV_WIFI_PROP_IPV4_ADDR_ID: {
            char *ip = wifi_manager_get_ip();
            result->val.type = XIOT_PROPERTY_TYPE_STRING;
            result->val.s = ip?strdup(ip):NULL;
        }break;
        case SRV_WIFI_PROP_MAC_ID: {
            char *mac = wifi_manager_get_mac();
            result->val.type = XIOT_PROPERTY_TYPE_STRING;
            result->val.s = mac?strdup(mac):NULL;
        }break;
        case SRV_WIFI_PROP_IPV4_MASK_ID: {
            char *mask = wifi_manager_get_mask();
            result->val.type = XIOT_PROPERTY_TYPE_STRING;
            result->val.s = mask?strdup(mask):NULL;
        }break;
        case SRV_WIFI_PROP_RSSI_ID: {
            result->val.type = XIOT_PROPERTY_TYPE_INT8;
            result->val.u = wifi_manager_get_rssi();
        }break;
        default:
        result->status = -1;
        result->description = "Not support this property.";
    }
}

void service_speaker_notify()
{
    int prop_count = 3+1; //speaker+mic servcie
    xiot_prop_info_t *infos = heap_caps_malloc((prop_count) * sizeof(xiot_prop_info_t), MALLOC_CAP_SPIRAM);
    if (!infos) {
        return;
    }
    xiot_prop_val_t *vals = heap_caps_malloc((prop_count) * sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
    if (!vals) {
        free(vals);
        return;
    }
    memset(infos, 0, prop_count * sizeof(xiot_prop_info_t));
    memset(vals, 0, prop_count * sizeof(xiot_prop_val_t));

    int count = 0;

    int vol = 0;
    board_get_output_volume(&vol);
    infos[count].did = did_get()?did_get():"@@@@@@@@";
    infos[count].siid = SRV_SPEAKER_ID;
    infos[count].piid = SRV_SPEAKER_PROP_VOLUME_ID;   
    vals[count].type = XIOT_PROPERTY_TYPE_UINT8;
    vals[count].u = vol;
    count++;

    infos[count].did = did_get()?did_get():"@@@@@@@@";
    infos[count].siid = SRV_SPEAKER_ID;
    infos[count].piid = SRV_SPEAKER_PROP_AUDIO_ENABLE_ID;   
    vals[count].type = XIOT_PROPERTY_TYPE_BOOL;
    vals[count].u = audio_enable_get()?1:0;
    count++;

    infos[count].did = did_get()?did_get():"@@@@@@@@";
    infos[count].siid = SRV_SPEAKER_ID;
    infos[count].piid = SRV_SPEAKER_PROP_MUTE_ID;   
    vals[count].type = XIOT_PROPERTY_TYPE_BOOL;
    vals[count].u = board_output_is_enable()?0:1;
    count++;

    infos[count].did = did_get()?did_get():"@@@@@@@@";
    infos[count].siid = SRV_MIC_ID;
    infos[count].piid = SRV_MIC_PROP_MUTE_ID;   
    vals[count].type = XIOT_PROPERTY_TYPE_BOOL;
    vals[count].u = board_input_is_enable()?0:1;
    count++;
   
    char ids[XIOT_CLOUD_MSG_ID_STRING_SIZE] = {0};
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_notify = xiot_property_notify_message_create(ids, infos, vals, count);
    xcp_client_send(get_xcp_client_ctx(), prop_notify);
    for (int i = 0; i < count; i++) {
        cloud_property_val_release(vals + i);
    }    
    free(infos);
    free(vals);
    cJSON_Delete(prop_notify);
}

void service_speaker_change(int prop_count, int piids[])
{
    if (prop_count <= 0) {
        return;
    }

    xiot_prop_info_t *infos = heap_caps_malloc((prop_count) * sizeof(xiot_prop_info_t), MALLOC_CAP_SPIRAM);
    if (!infos) {
        return;
    }
    xiot_prop_val_t *vals = heap_caps_malloc((prop_count) * sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
    if (!vals) {
        free(vals);
        return;
    }
    memset(infos, 0, prop_count * sizeof(xiot_prop_info_t));
    memset(vals, 0, prop_count * sizeof(xiot_prop_val_t));

    int count = 0, i;
    for ( i = 0; i < prop_count; i++) {
        switch(piids[i]) {
        case SRV_SPEAKER_PROP_VOLUME_ID: {
            int vol = 0;
            board_get_output_volume(&vol);
            infos[count].piid = SRV_SPEAKER_PROP_VOLUME_ID;   
            vals[count].type = XIOT_PROPERTY_TYPE_UINT8;
            vals[count].u = vol;
            count++;
        }break;
        case SRV_SPEAKER_PROP_AUDIO_ENABLE_ID: {
            infos[count].piid = SRV_SPEAKER_PROP_AUDIO_ENABLE_ID;   
            vals[count].type = XIOT_PROPERTY_TYPE_BOOL;
            vals[count].u = audio_enable_get()?1:0;
            count++;
        }break;
        case SRV_SPEAKER_PROP_MUTE_ID: {            
            infos[count].piid = SRV_SPEAKER_PROP_MUTE_ID;   
            vals[count].type = XIOT_PROPERTY_TYPE_BOOL;
            vals[count].u = speaker_enable_get()?0:1;
            count++;
        }break;
        }
    }
    for (i = 0; i < count; i++) {
        infos[i].did = did_get()?did_get():"@@@@@@@@";
        infos[i].siid = SRV_SPEAKER_ID;
    }
    
    char ids[XIOT_CLOUD_MSG_ID_STRING_SIZE] = {0};
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_notify = xiot_property_change_message_create(ids, infos, vals, count);
    xcp_client_send(get_xcp_client_ctx(), prop_notify);
    for (i = 0; i < count; i++) {
        cloud_property_val_release(vals + i);
    }    
    free(infos);
    free(vals);
    cJSON_Delete(prop_notify);
}

void service_speaker_read(int piid, xiot_prop_result_t *result)
{   
    result->status = 0;
    result->description = "OK";

    switch(piid) {
    case SRV_SPEAKER_PROP_VOLUME_ID: {
        int vol = 0;
        board_get_output_volume(&vol);
        result->val.type = XIOT_PROPERTY_TYPE_UINT8;
        result->val.u = vol;
    }break;
    case SRV_SPEAKER_PROP_AUDIO_ENABLE_ID: {
        result->val.type = XIOT_PROPERTY_TYPE_BOOL;
        result->val.u = audio_enable_get()?1:0;
    }break;
    case SRV_SPEAKER_PROP_MUTE_ID: { 
        result->val.type = XIOT_PROPERTY_TYPE_BOOL;
        result->val.u = speaker_enable_get()?0:1;
    }break;
    default:
        result->status = -1;
        result->description = "Not support the property.";
    }
    return;
}

void service_speaker_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)
{
    result->status = 0;
    result->description = "OK";

    switch(piid) {
        case SRV_SPEAKER_PROP_VOLUME_ID:{
            uint8_t volume = (uint8_t)prop_val_to_int(val);
            joyinside_log_info("Spec property write speaker vol: %d", volume);
            joyinside_set_vol(volume);
            protocol_write_vol_change_notify();
        }break;
        case SRV_SPEAKER_PROP_AUDIO_ENABLE_ID: {
            bool enable = (prop_val_to_int(val) != 0)?true:false;
            if (enable != audio_enable_get()) {
                audio_enable_set(enable);
                protocol_write_audio_enable_notify(enable);
            }
        }break;
        case SRV_SPEAKER_PROP_MUTE_ID: {
            bool enable = (prop_val_to_int(val) == 0)?true:false;
            if (enable != speaker_enable_get()) {
                speaker_enable_set(enable);
                //protocol_write_audio_enable_notify(enable);
            }
        }break;
        default:
            result->status = -1;
            result->description = "Not Support this property.";
        break;
    }
}

void service_mic_change(int prop_count, int piids[])
{
    if (prop_count <= 0) {
        return;
    }
    xiot_prop_info_t *infos = heap_caps_malloc((prop_count) * sizeof(xiot_prop_info_t), MALLOC_CAP_SPIRAM);
    if (!infos) {
        return;
    }
    xiot_prop_val_t *vals = heap_caps_malloc((prop_count) * sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
    if (!vals) {
        free(vals);
        return;
    }
    memset(infos, 0, prop_count * sizeof(xiot_prop_info_t));
    memset(vals, 0, prop_count * sizeof(xiot_prop_val_t));

    int i, count = 0;
    for (i = 0; i < prop_count; i++) {
        switch(piids[i]) {
            case SRV_MIC_PROP_MUTE_ID:{
                infos[count].piid = SRV_MIC_PROP_MUTE_ID;   
                vals[count].type = XIOT_PROPERTY_TYPE_BOOL;
                vals[count].u = mic_enable_get()?0:1;
                count++;
            }break;
        }
    }

    for (i = 0; i < count; i++) {
        infos[i].did = did_get()?did_get():"@@@@@@@@";
        infos[i].siid = SRV_MIC_ID;
    }

    char ids[XIOT_CLOUD_MSG_ID_STRING_SIZE] = {0};
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_notify = xiot_property_change_message_create(ids, infos, vals, count);
    xcp_client_send(get_xcp_client_ctx(), prop_notify);
    for (int i = 0; i < count; i++) {
        cloud_property_val_release(vals + i);
    }    
    free(infos);
    free(vals);
    cJSON_Delete(prop_notify);
}

void service_mic_read(int piid, xiot_prop_result_t *result)
{
    result->status = 0;
    result->description = "OK";
    switch(piid) {
        case SRV_MIC_PROP_MUTE_ID:{ 
            result->val.type = XIOT_PROPERTY_TYPE_BOOL;
            result->val.u = mic_enable_get()?0:1;
        }break;
        default: {
            result->status = -1;
            result->description = "Not support this property.";
        }
    }
}

void service_mic_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)
{
    result->status = 0;
    result->description = "OK";

    switch(piid) {
        case SRV_MIC_PROP_MUTE_ID:{
            bool enable = (prop_val_to_int(val) != 0)?false:true;
            joyinside_log_info("Spec property write mic enalbe: %s", enable?"true":"false");
            mic_enable_set(enable);
            //protocol_write_vol_change_notify();
        }break;
        default:
            result->status = -1;
            result->description = "Not Support this property.";
        break;
    }
}

#define VENDORID_SIZE 32
#define BOTID_SIZE 64
#define APPID_SIZE 32

void service_joyinside_notify()
{
    int i, count = 0, prop_count = 7;
    xiot_prop_info_t *infos = heap_caps_malloc((prop_count) * sizeof(xiot_prop_info_t), MALLOC_CAP_SPIRAM);
    if (!infos) {
        return;
    }
    xiot_prop_val_t *vals = heap_caps_malloc((prop_count) * sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
    if (!vals) {
        free(infos);
        return;
    }
    memset(infos, 0, prop_count * sizeof(xiot_prop_info_t));
    memset(vals, 0, prop_count * sizeof(xiot_prop_val_t));

    infos[count].piid = SRV_JOYINSIDE_PROP_FULL_DUPLEX_ID;   
    vals[count].type = XIOT_PROPERTY_TYPE_BOOL;
    vals[count].u = chat_full_duplex_get()?1:0;
    count++;

    infos[count].piid = SRV_JOYINSIDE_PROP_PERSISTENT_DIALOGUE_ID;   
    vals[count].type = XIOT_PROPERTY_TYPE_UINT16;
    vals[count].u = chat_persistent_dialogue_get();
    count++;

    
    infos[count].piid = SRV_JOYINSIDE_PROP_VOICE_WAKEUP_ID;   
    vals[count].type = XIOT_PROPERTY_TYPE_BOOL;
    vals[count].u = voice_wakeup_get()?1:0;
    count++;

    infos[count].piid = SRV_JOYINSIDE_PROP_NEARBY_WAKEUP_ID;   
    vals[count].type = XIOT_PROPERTY_TYPE_BOOL;
    vals[count].u = voice_wakeup_nearby_get()?1:0;
    count++;

    char *vendorid = heap_caps_malloc(VENDORID_SIZE, MALLOC_CAP_SPIRAM);
    if (vendorid) {
        memset(vendorid, 0x00, VENDORID_SIZE);
        if ( get_info_by_key(JOYINSIDE_KV_JOYINSIDE_VENDORID, vendorid, VENDORID_SIZE) == JOYINSIDE_OK) {
            infos[count].piid = SRV_JOYINSIDE_PROP_VENDORID_ID;   
            vals[count].type = XIOT_PROPERTY_TYPE_STRING;
            vals[count].s = vendorid;
            count++;
        } else {
            free(vendorid);
        }
    }
   
    char *botid = malloc(BOTID_SIZE);
    if (botid) {
        memset(botid, 0x00, BOTID_SIZE);
        if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_BOTID, botid, BOTID_SIZE) == JOYINSIDE_OK ) {
            infos[count].piid = SRV_JOYINSIDE_PROP_BOTID_ID;   
            vals[count].type = XIOT_PROPERTY_TYPE_STRING;
            vals[count].s = botid;
            count++;
        } else {
            free(botid);
        }
    }
   
    char *appid = malloc(APPID_SIZE);
    if (appid ) {
        memset(appid, 0x00, APPID_SIZE);
        if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_APPID, appid, APPID_SIZE) == JOYINSIDE_OK ) {
            infos[count].piid = SRV_JOYINSIDE_PROP_APPID_ID;   
            vals[count].type = XIOT_PROPERTY_TYPE_STRING;
            vals[count].s = appid;
            count++;
        } else {
            free(appid);
        }
    }

    for (i = 0; i < count; i++) {
        infos[i].did = did_get()?did_get():"@@@@@@@@";
        infos[i].siid = SRV_JOYINSIDE_ID;
    }

    char ids[XIOT_CLOUD_MSG_ID_STRING_SIZE] = {0};
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_notify = xiot_property_notify_message_create(ids, infos, vals, count);
    xcp_client_send(get_xcp_client_ctx(), prop_notify);
    for (i = 0; i < count; i++) {
        cloud_property_val_release(vals + i);
    }    
    free(infos);
    free(vals);
    cJSON_Delete(prop_notify);
}

void service_joyinside_change(int prop_count, int piids[])
{
    int i, count = 0;
    xiot_prop_info_t *infos = heap_caps_malloc((prop_count) * sizeof(xiot_prop_info_t), MALLOC_CAP_SPIRAM);
    if (!infos) {
        return;
    }
    xiot_prop_val_t *vals = heap_caps_malloc((prop_count) * sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
    if (!vals) {
        free(vals);
        return;
    }
    memset(infos, 0, prop_count * sizeof(xiot_prop_info_t));
    memset(vals, 0, prop_count * sizeof(xiot_prop_val_t));
    for (i = 0; i < prop_count; i++) {
        switch(piids[i]) {
        case SRV_JOYINSIDE_PROP_FULL_DUPLEX_ID: {
            infos[count].piid = SRV_JOYINSIDE_PROP_FULL_DUPLEX_ID;   
            vals[count].type = XIOT_PROPERTY_TYPE_BOOL;
            vals[count].u = chat_full_duplex_get()?1:0;
            count++;
        }break;
        case SRV_JOYINSIDE_PROP_PERSISTENT_DIALOGUE_ID: {
            infos[count].piid = SRV_JOYINSIDE_PROP_PERSISTENT_DIALOGUE_ID;   
            vals[count].type = XIOT_PROPERTY_TYPE_UINT16;
            vals[count].u = chat_persistent_dialogue_get();
            count++;
        }break;
        case SRV_JOYINSIDE_PROP_VOICE_WAKEUP_ID: {
            infos[count].piid = SRV_JOYINSIDE_PROP_VOICE_WAKEUP_ID;   
            vals[count].type = XIOT_PROPERTY_TYPE_BOOL;
            vals[count].u = voice_wakeup_get()?1:0;
            count++;
        }break;
        case SRV_JOYINSIDE_PROP_NEARBY_WAKEUP_ID: {
            infos[count].piid = SRV_JOYINSIDE_PROP_NEARBY_WAKEUP_ID;   
            vals[count].type = XIOT_PROPERTY_TYPE_BOOL;
            vals[count].u = voice_wakeup_nearby_get()?1:0;
            count++;
        }break;
        case SRV_JOYINSIDE_PROP_VENDORID_ID: {
            char *vendorid = malloc(VENDORID_SIZE);
            if (vendorid) {
                if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_VENDORID, vendorid, VENDORID_SIZE) == JOYINSIDE_OK ) {
                    infos[count].piid = SRV_JOYINSIDE_PROP_VENDORID_ID;   
                    vals[count].type = XIOT_PROPERTY_TYPE_STRING;
                    vals[count].s = NULL;
                    vals[count].s = strdup(vendorid);
                } else {
                    free(vendorid);
                }
            }
            count++;
        }break;
        case SRV_JOYINSIDE_PROP_BOTID_ID:{            
            char *botid = malloc(BOTID_SIZE);
            if (botid) {
                memset(botid, 0x00, BOTID_SIZE);
                if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_BOTID, botid, BOTID_SIZE) == JOYINSIDE_OK ) {
                    infos[count].piid = SRV_JOYINSIDE_PROP_BOTID_ID;   
                    vals[count].type = XIOT_PROPERTY_TYPE_STRING;
                    vals[count].s = botid;
                    count++;
                } else {
                    free(botid);
                }           
            } 
        }break;
        case SRV_JOYINSIDE_PROP_APPID_ID:{
            char *appid = malloc(APPID_SIZE);
            if (appid) {
                memset(appid, 0x00, APPID_SIZE);
                if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_APPID, appid, APPID_SIZE) == JOYINSIDE_OK ) {
                    infos[count].piid = SRV_JOYINSIDE_PROP_APPID_ID;   
                    vals[count].type = XIOT_PROPERTY_TYPE_STRING;
                    vals[count].s = appid;
                    count++;
                } else {
                    free(appid);
                }
            }
        }break;
        }
    }

    if (count <= 0) {
        return;
    }

    for (i = 0; i < count; i++) {
        infos[i].did = did_get()?did_get():"@@@@@@@@";
        infos[i].siid = SRV_JOYINSIDE_ID;
    }

    char ids[XIOT_CLOUD_MSG_ID_STRING_SIZE] = {0};
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_notify = xiot_property_change_message_create(ids, infos, vals, count);
    xcp_client_send(get_xcp_client_ctx(), prop_notify);
    for (i = 0; i < count; i++) {
        cloud_property_val_release(vals + i);
    }    
    free(infos);
    free(vals);
    cJSON_Delete(prop_notify);

    return;
}

void service_joyinside_read(int piid, xiot_prop_result_t *result)
{
    result->status = 0;
    result->description = "OK";
    switch(piid) {
        case SRV_JOYINSIDE_PROP_FULL_DUPLEX_ID: {
            result->val.type = XIOT_PROPERTY_TYPE_BOOL;
            result->val.u = chat_full_duplex_get()?1:0;
        }break;
        case SRV_JOYINSIDE_PROP_PERSISTENT_DIALOGUE_ID: {
            result->val.type = XIOT_PROPERTY_TYPE_UINT16;
            result->val.u = chat_persistent_dialogue_get();
        }break;
        case SRV_JOYINSIDE_PROP_VOICE_WAKEUP_ID: {
            result->val.type = XIOT_PROPERTY_TYPE_BOOL;
            result->val.u = voice_wakeup_get()?1:0;
        }break;
        case SRV_JOYINSIDE_PROP_NEARBY_WAKEUP_ID: {
            result->val.type = XIOT_PROPERTY_TYPE_BOOL;
            result->val.u = voice_wakeup_nearby_get()?1:0;
        }break;
        case SRV_JOYINSIDE_PROP_VENDORID_ID: {            
            char vendorid[32] = {0x00};
            if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_VENDORID, vendorid, sizeof(vendorid)) == JOYINSIDE_OK ) {
                result->val.type = XIOT_PROPERTY_TYPE_STRING;
                result->val.s = strdup(vendorid);
            }else {
                result->status = -1;
                result->description = "Not find this property.";
            }
        }break;
        case SRV_JOYINSIDE_PROP_BOTID_ID:{            
            char botid[64] = {0x00};
            if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_BOTID, botid, sizeof(botid)) == JOYINSIDE_OK ) {
                result->val.type = XIOT_PROPERTY_TYPE_STRING;
                result->val.s = strdup(botid);
            } else {
                result->status = -1;
                result->description = "Not find this property.";
            }
        }break;
        case SRV_JOYINSIDE_PROP_APPID_ID:{
            char appid[32] = {0x00};
            if (get_info_by_key(JOYINSIDE_KV_JOYINSIDE_APPID, appid, sizeof(appid)) == JOYINSIDE_OK ) {
                result->val.type = XIOT_PROPERTY_TYPE_STRING;
                result->val.s = strdup(appid);
            } else {
                result->status = -1;
                result->description = "Not find this property.";
            }
        }break;
        default: {
            result->status = -1;
            result->description = "Not support this property.";
        }
    }
    return;
}

void service_joyinside_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)
{
    result->status = 0;
    result->description = "OK";

    switch(piid) {
        case SRV_JOYINSIDE_PROP_FULL_DUPLEX_ID:{
            bool enable = (prop_val_to_int(val) == 0)?false:true;
            joyinside_log_info("Spec property write joyinside full duplex enalbe: %s", enable?"true":"false");
            chat_full_duplex_set(enable);
            //protocol_write_vol_change_notify();
        }break;
        case SRV_JOYINSIDE_PROP_PERSISTENT_DIALOGUE_ID: {
            int sec = prop_val_to_int(val);
            joyinside_log_info("Spec property write joyinside persistene dialogue: %d", sec);
            chat_persistent_dialogue_set(sec);
        }break;
        case SRV_JOYINSIDE_PROP_VOICE_WAKEUP_ID:{
            bool enable = (prop_val_to_int(val) != 0)?true:false;
            joyinside_log_info("Spec property write joyinside voice wakeup enalbe: %s", enable?"true":"false");
            voice_wakeup_set(enable);
        }break;
        case SRV_JOYINSIDE_PROP_NEARBY_WAKEUP_ID:{
            bool enable = (prop_val_to_int(val) != 0)?true:false;
            joyinside_log_info("Spec property write joyinside nearby wakeup enalbe: %s", enable?"true":"false");
            voice_wakeup_nearby_set(enable);
        }break;
        default:
            result->status = -1;
            result->description = "Not Support this property.";
        break;
    }
}



#define  ALARM_COMBIN_PROP_COUNT 6
void service_alarm_notify()
{
    int i, j, count = 0, prop_count = SRV_ALARM_PROP_ALARM_24_ID - SRV_ALARM_PROP_ALARM_1_ID + 1;
    xiot_prop_info_t *infos = heap_caps_malloc((prop_count) * sizeof(xiot_prop_info_t), MALLOC_CAP_SPIRAM);
    if (!infos) {
        return;
    }
    xiot_prop_val_t *vals = heap_caps_malloc((prop_count) * sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
    if (!vals) {
        free(infos);
        return;
    }
    memset(infos, 0, prop_count * sizeof(xiot_prop_info_t));
    memset(vals, 0, prop_count * sizeof(xiot_prop_val_t));

    for (i = 0; i < prop_count; i++) {
        struct xiot_props_s *cp = heap_caps_malloc(sizeof(xiot_props_t), MALLOC_CAP_SPIRAM);
        if (!cp) {
            joyinside_log_err("OOM at alloc the xiot_props_s(%d) in alarm notify", i);
            break;
        }
        cp->infos = heap_caps_malloc(sizeof(xiot_prop_info_t) * ALARM_COMBIN_PROP_COUNT, MALLOC_CAP_SPIRAM);
        if (!cp->infos) {
            free(cp);cp = NULL;
            joyinside_log_err("OOM at alloc the xiot_prop_info_t(%d) in alarm notify", i);
            break;
        }
        cp->vals = heap_caps_malloc(sizeof(xiot_prop_val_t) * ALARM_COMBIN_PROP_COUNT, MALLOC_CAP_SPIRAM);
        if (!cp->vals) {
            free(cp->vals);cp->vals = NULL;
            free(cp);cp = NULL;
            joyinside_log_err("OOM at alloc the xiot_prop_val_t(%d) in alarm notify", i);
            break;
        }

        cp->prop_cnt = ALARM_COMBIN_PROP_COUNT;
        char *schedule = alarm_job_get_schedule(i);
        cp->infos[0].piid = SRV_ALARM_PROP_CRON_ID;
        cp->vals[0].type = XIOT_PROPERTY_TYPE_STRING;
        cp->vals[0].s = schedule?strdup(schedule):NULL;

        char *text = alarm_job_get_text(i);
        cp->infos[1].piid = SRV_ALARM_PROP_ALARM_TEXT_ID;
        cp->vals[1].type = XIOT_PROPERTY_TYPE_STRING;
        cp->vals[1].s = text?strdup(text):NULL;

        cp->infos[2].piid = SRV_ALARM_PROP_ENABLE_ID;
        cp->vals[2].type = XIOT_PROPERTY_TYPE_BOOL;
        cp->vals[2].u = alarm_job_get_enable(i)?1:0;

        cp->infos[3].piid = SRV_ALARM_PROP_PLAY_MODE_ID;
        cp->vals[3].type = XIOT_PROPERTY_TYPE_UINT8;
        cp->vals[3].u = alarm_job_get_play_mode(i);

        cp->infos[4].piid = SRV_ALARM_PROP_TIME_MODE_ID;
        cp->vals[4].type = XIOT_PROPERTY_TYPE_UINT8;
        cp->vals[4].u = alarm_job_get_mode(i);

        cp->infos[5].piid = SRV_ALARM_PROP_USED_ID;
        cp->vals[5].type = XIOT_PROPERTY_TYPE_BOOL;
        cp->vals[5].u = alarm_job_get_used(i)?1:0;
        
        for (j = 0; j < ALARM_COMBIN_PROP_COUNT; j++) {
            cp->infos[j].did = did_get()?did_get():"@@@@@@@@";
            cp->infos[j].siid = SRV_ALARM_ID;
        }

        infos[count].piid = SRV_ALARM_PROP_ALARM_1_ID+i;   
        vals[count].type = XIOT_PROPERTY_TYPE_COMBINATION;
        vals[count].p = cp;
        count++;
    }

    for (i = 0; i < count; i++) {
        infos[i].did = did_get()?did_get():"@@@@@@@@";
        infos[i].siid = SRV_ALARM_ID;
    }

    char ids[XIOT_CLOUD_MSG_ID_STRING_SIZE] = {0};
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_notify = xiot_property_notify_message_create(ids, infos, vals, count);
    xcp_client_send(get_xcp_client_ctx(), prop_notify);
    for (i = 0; i < count; i++) {
        cloud_property_val_release(vals + i);
    }    
    free(infos);
    free(vals);
    cJSON_Delete(prop_notify);
}

void service_alarm_change(int prop_count, int piids[])
{
    int i,j, count = 0;
    xiot_prop_info_t *infos = heap_caps_malloc((prop_count) * sizeof(xiot_prop_info_t), MALLOC_CAP_SPIRAM);
    if (!infos) {
        return;
    }
    xiot_prop_val_t *vals = heap_caps_malloc((prop_count) * sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
    if (!vals) {
        free(vals);
        return;
    }
    memset(infos, 0, prop_count * sizeof(xiot_prop_info_t));
    memset(vals, 0, prop_count * sizeof(xiot_prop_val_t));

    for (i = 0; i < prop_count; i++) {

        struct xiot_props_s *cp = heap_caps_malloc(sizeof(struct xiot_props_s), MALLOC_CAP_SPIRAM);
        if (!cp) {
            joyinside_log_err("OOM at alloc the xiot_props_s(%d) in alarm notify", i);
            break;
        }
        cp->infos = heap_caps_malloc(sizeof(xiot_prop_info_t) * ALARM_COMBIN_PROP_COUNT, MALLOC_CAP_SPIRAM);
        if (!cp->infos) {
            free(cp);cp = NULL;
            joyinside_log_err("OOM at alloc the xiot_prop_info_t(%d) in alarm notify", i);
            break;
        }
        cp->vals = heap_caps_malloc(sizeof(xiot_prop_val_t) * ALARM_COMBIN_PROP_COUNT, MALLOC_CAP_SPIRAM);
        if (!cp->vals) {
            free(cp->vals);cp->vals = NULL;
            free(cp);cp = NULL;
            joyinside_log_err("OOM at alloc the xiot_prop_val_t(%d) in alarm notify", i);
            break;
        }

        cp->prop_cnt = ALARM_COMBIN_PROP_COUNT;
        char *schedule = alarm_job_get_schedule(piids[i]-SRV_ALARM_PROP_ALARM_1_ID);
        cp->infos[0].piid = SRV_ALARM_PROP_CRON_ID;
        cp->vals[0].type = XIOT_PROPERTY_TYPE_STRING;
        cp->vals[0].s = schedule?strdup(schedule):NULL;

        char *text = alarm_job_get_text(piids[i]-SRV_ALARM_PROP_ALARM_1_ID);
        cp->infos[1].piid = SRV_ALARM_PROP_ALARM_TEXT_ID;
        cp->vals[1].type = XIOT_PROPERTY_TYPE_STRING;
        cp->vals[1].s = text?strdup(text):NULL;

        cp->infos[2].piid = SRV_ALARM_PROP_ENABLE_ID;
        cp->vals[2].type = XIOT_PROPERTY_TYPE_BOOL;
        cp->vals[2].u = alarm_job_get_enable(piids[i]-SRV_ALARM_PROP_ALARM_1_ID)?1:0;

        cp->infos[3].piid = SRV_ALARM_PROP_PLAY_MODE_ID;
        cp->vals[3].type = XIOT_PROPERTY_TYPE_UINT8;
        cp->vals[3].u = alarm_job_get_play_mode(piids[i]-SRV_ALARM_PROP_ALARM_1_ID);

        cp->infos[4].piid = SRV_ALARM_PROP_TIME_MODE_ID;
        cp->vals[4].type = XIOT_PROPERTY_TYPE_UINT8;
        cp->vals[4].u = alarm_job_get_mode(piids[i]-SRV_ALARM_PROP_ALARM_1_ID);

        cp->infos[5].piid = SRV_ALARM_PROP_USED_ID;
        cp->vals[5].type = XIOT_PROPERTY_TYPE_BOOL;
        cp->vals[5].u = alarm_job_get_used(piids[i]-SRV_ALARM_PROP_ALARM_1_ID)?1:0;
        
        for (j = 0; j < ALARM_COMBIN_PROP_COUNT; j++) {
            cp->infos[j].did = did_get()?did_get():"@@@@@@@@";
            cp->infos[j].siid = SRV_ALARM_ID;
        }

        infos[count].piid = piids[i];   
        vals[count].type = XIOT_PROPERTY_TYPE_COMBINATION;
        vals[count].p = cp;
        count++;
    }

    for (i = 0; i < count; i++) {
        infos[i].did = did_get()?did_get():"@@@@@@@@";
        infos[i].siid = SRV_ALARM_ID;
    }

    char ids[XIOT_CLOUD_MSG_ID_STRING_SIZE] = {0};
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_notify = xiot_property_change_message_create(ids, infos, vals, count);
    xcp_client_send(get_xcp_client_ctx(), prop_notify);
    for (i = 0; i < count; i++) {
        cloud_property_val_release(vals + i);
    }    
    free(infos);
    free(vals);
    cJSON_Delete(prop_notify);
}

void service_alarm_read(int piid, xiot_prop_result_t *result)
{
    result->status = 0;
    result->description = "OK";
    xiot_props_t *props = (xiot_props_t *)calloc(1, sizeof(xiot_props_t));
    if (!props) {
        joyinside_log_err("malloc props failed\r\n");
        goto service_alarm_read_failed;
    }
    int i, j;
    props->infos = (xiot_prop_info_t *)calloc(6, sizeof(xiot_prop_info_t));
    if (!props->infos) {
        joyinside_log_err("malloc props->infos fail \r\n");
        free(props);
        goto service_alarm_read_failed;
    }
    props->vals = (xiot_prop_val_t *)calloc(6, sizeof(xiot_prop_val_t));
    if (!props->vals) {
        joyinside_log_err("malloc props->vals fail \r\n");
        free(props->infos);
        free(props);
        goto service_alarm_read_failed;
    }
    
    props->prop_cnt = ALARM_COMBIN_PROP_COUNT;
    char *schedule = alarm_job_get_schedule(piid-SRV_ALARM_PROP_ALARM_1_ID);
    props->infos[0].piid = SRV_ALARM_PROP_CRON_ID;
    props->vals[0].type = XIOT_PROPERTY_TYPE_STRING;
    props->vals[0].s = schedule?strdup(schedule):NULL;

    char *text = alarm_job_get_text(piid-SRV_ALARM_PROP_ALARM_1_ID);
    props->infos[1].piid = SRV_ALARM_PROP_ALARM_TEXT_ID;
    props->vals[1].type = XIOT_PROPERTY_TYPE_STRING;
    props->vals[1].s = text?strdup(text):NULL;

    props->infos[2].piid = SRV_ALARM_PROP_ENABLE_ID;
    props->vals[2].type = XIOT_PROPERTY_TYPE_BOOL;
    props->vals[2].u = alarm_job_get_enable(piid-SRV_ALARM_PROP_ALARM_1_ID)?1:0;

    props->infos[3].piid = SRV_ALARM_PROP_PLAY_MODE_ID;
    props->vals[3].type = XIOT_PROPERTY_TYPE_UINT8;
    props->vals[3].u = alarm_job_get_play_mode(piid-SRV_ALARM_PROP_ALARM_1_ID);

    props->infos[4].piid = SRV_ALARM_PROP_TIME_MODE_ID;
    props->vals[4].type = XIOT_PROPERTY_TYPE_UINT8;
    props->vals[4].u = alarm_job_get_mode(piid-SRV_ALARM_PROP_ALARM_1_ID);

    props->infos[5].piid = SRV_ALARM_PROP_USED_ID;
    props->vals[5].type = XIOT_PROPERTY_TYPE_BOOL;
    props->vals[5].u = alarm_job_get_used(piid-SRV_ALARM_PROP_ALARM_1_ID)?1:0;
    
    for (j = 0; j < ALARM_COMBIN_PROP_COUNT; j++) {
        props->infos[j].did = did_get()?did_get():"@@@@@@@@";
        props->infos[j].siid = SRV_ALARM_ID;
    }
    result->val.type = XIOT_PROPERTY_TYPE_COMBINATION;
    result->val.p = props;
    return;

service_alarm_read_failed:
    if (props) {
        if (props->infos) {
            free(props->infos);
            props->infos = NULL;
        }
        if (props->vals) {
            free(props->vals);
        }
        free(props);
        props = NULL;
    }
    
    result->status = -1;
    result->description = "alarm get failed";
    return;
}

void service_alarm_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)
{
    if (piid < SRV_ALARM_PROP_ALARM_1_ID || piid > SRV_ALARM_PROP_ALARM_24_ID) {
        result->status = -1;
        result->description = "Not support this properties.";
        return;
    }
    if (val->type != XIOT_PROPERTY_TYPE_COMBINATION || !val->p) {
        result->status = -1;
        result->description = "The property type isn't combination.";
        return;
    }
    
    result->status = 0;
    result->description = "OK";

    int i;
    xiot_props_t *props = val->p;
    char *schedule = NULL, *alarm_text = NULL;
    bool enable = false, used = false;
    int play_mode = 0, time_mode = 0;
    for (i = 0; i < props->prop_cnt; i++) {
        switch(props->infos[i].piid) {
            case SRV_ALARM_PROP_CRON_ID: {
                if (props->vals[i].type == XIOT_PROPERTY_TYPE_STRING) {
                    schedule = props->vals[i].s;     
                }
            }break;
            case SRV_ALARM_PROP_ALARM_TEXT_ID: {
                if (props->vals[i].type == XIOT_PROPERTY_TYPE_STRING) {
                    alarm_text = props->vals[i].s;
                }
            }break;
            case SRV_ALARM_PROP_ENABLE_ID: {
                if (props->vals[i].type == XIOT_PROPERTY_TYPE_BOOL) {
                    enable = (prop_val_to_int(&(props->vals[i])) != 0)?true:false;
                }
            }break;
            case SRV_ALARM_PROP_PLAY_MODE_ID:
                play_mode = prop_val_to_int(&(props->vals[i]));
                break;
            case SRV_ALARM_PROP_TIME_MODE_ID:
                time_mode = prop_val_to_int(&(props->vals[i]));
                break;
            case SRV_ALARM_PROP_USED_ID: {
                if (props->vals[i].type == XIOT_PROPERTY_TYPE_BOOL) {
                    used = (prop_val_to_int(&(props->vals[i])) != 0)?true:false;
                }
                break;
            }
        }
    }
    joyinside_log_debug("service alarm write: %d, %s, %s, %s, %d, %d, %s", 
        piid - SRV_ALARM_PROP_ALARM_1_ID, 
        schedule, 
        enable?"true":"false", 
        used?"true":"false",
        play_mode,
        time_mode, 
        alarm_text?alarm_text:"NULL");
    int text_len = alarm_text?strlen(alarm_text):0;
    if (cron_alarm_job_modify(piid - SRV_ALARM_PROP_ALARM_1_ID, 
        schedule, enable, used, play_mode, time_mode, text_len, alarm_text) != JOYINSIDE_ERR_OK) {
            result->status = -1;
            result->description = "cron illegal expression";
        }

    return;
}

void module_propites_notify()
{

    service_devinfo_notify();

    service_wifi_notify();

    service_speaker_notify();

    service_joyinside_notify();    

    service_timer_notify();

    service_alarm_notify();
}
