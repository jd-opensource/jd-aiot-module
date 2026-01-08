#include "xcp_client.h"
#include <stddef.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

#include "cloud.h"
#include "dev_info.h"
#include "hal_log.h"
#include "hal_kv_db.h"
#include "global.h"
#include "object_model.h"
#include "ac_protocol.h"
#include "ota.h"
#include "mbedtls/md5.h"
#include "wifi_manager.h"
#include "http_auth.h"
#include "timestamp_calc.h"
#include "air_conditioner_timer.h"
#include "transmission_timing.h"

static void *g_client_ctx = NULL;

static const char *server_url = NULL;
void cloud_set_url(const char *url)
{
    server_url = url;
}


void cloud_info_delete(void)
{
    set_bind_user(NULL);
}

static void device_contorl_write(const char *id, int siid, int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)
{
    int ret = -1;
    switch (piid) {
    case AC_PIID_POWER:
        if (val->type != XIOT_PROPERTY_TYPE_BOOL) {
            hal_log_err("piid on val-type(%d) not uint8_t", val->type);
        } else {
            ac_set_value_t ac_val = {
                .type = val->type,
                .val_bool = val->u
            };
            ret = ac_set_command_status(AC_CMD_POWER, ac_val);
        }
        break;
    case AC_PIID_MODE:
        if (val->type != XIOT_PROPERTY_TYPE_NUMBER) {
            hal_log_err("piid on val-type(%d) not uint8_t", val->type);
        } else {
            ac_set_value_t ac_val = {
                .type = val->type,
                .val_number = val->f
            };
            int mode = (int)val->f;
            if ((mode == AC_MODE_HEAT) && (get_ac_idu_type() == XF_IDU_WALL_MOUNTED_ONLY_COOL)) {
                break;
            }
            ret = ac_set_command_status(AC_CMD_MODE, ac_val);
            
        }
        break;
    case AC_PIID_TARGET_TEMP:
        if (val->type != XIOT_PROPERTY_TYPE_NUMBER) {
            hal_log_err("piid on val-type(%d) not uint8_t", val->type);
        } else {
            ac_set_value_t ac_val = {
                .type = val->type,
                .val_number = val->f - 16
            };
            ret = ac_set_command_status(AC_CMD_TARGET_TEMP, ac_val);
        }
        break;
    case AC_PIID_FAN_LEVEL:
        if (val->type != XIOT_PROPERTY_TYPE_NUMBER) {
            hal_log_err("piid on val-type(%d) not uint8_t", val->type);
        } else {
            ac_set_value_t ac_val = {0};
            ac_val.type = val->type;
            if (val->f == 0) {
                ac_val.val_number = FAN_AUTO;
            } else if (val->f == 1) {
                ac_val.val_number = FAN_LOW;
            } else if (val->f == 2) {
                ac_val.val_number = FAN_MIDDLE;
            } else if (val->f == 3) {
                ac_val.val_number = FAN_HIGH;
            }
            ret = ac_set_command_status(AC_CMD_FAN_LEVEL, ac_val);
        }
        break;
    case AC_PIID_FAN_HORI:
        if (val->type != XIOT_PROPERTY_TYPE_BOOL) {
            hal_log_err("piid on val-type(%d) not bool", val->type);
        } else {
            ac_set_value_t ac_val = {
                .type = val->type,
                .val_bool = val->u
            };
            ret = ac_set_command_status(AC_CMD_SWING_HORIZONTAL, ac_val);
        }
        break;
    case AC_PIID_FAN_VERT:
        if (val->type != XIOT_PROPERTY_TYPE_BOOL) {
            hal_log_err("piid on val-type(%d) not bool", val->type);
        } else {
            ac_set_value_t ac_val = {
                .type = val->type,
                .val_bool = val->u
            };
            ret = ac_set_command_status(AC_CMD_SWING_VERTICAL, ac_val);
        }
        break;
    case AC_PIID_STRONG:
        if (val->type != XIOT_PROPERTY_TYPE_BOOL) {
            hal_log_err("piid on val-type(%d) not bool", val->type);
        } else {
            ac_set_value_t ac_val = {
                .type = val->type,
                .val_bool = val->u
            };
            ret = ac_set_command_status(AC_CMD_STRONG_MODE, ac_val);
        }
        break;
    case AC_PIID_SLEEP:
        if (val->type != XIOT_PROPERTY_TYPE_BOOL) {
            hal_log_err("piid on val-type(%d) not bool", val->type);
        } else {
            ac_set_value_t ac_val = {
                .type = val->type,
                .val_bool = val->u
            };
            ret = ac_set_command_status(AC_CMD_SLEEP, ac_val);
        }
        break;
    case AC_PIID_ECO:
        if (val->type != XIOT_PROPERTY_TYPE_BOOL) {
            hal_log_err("piid on val-type(%d) not bool", val->type);
        } else {
            ac_set_value_t ac_val = {
                .type = val->type,
                .val_bool = val->u
            };
            ret = ac_set_command_status(AC_CMD_ECO_MODE, ac_val);
        }
        break;
    case AC_PIID_CLEAN:
        if (val->type != XIOT_PROPERTY_TYPE_BOOL) {
            hal_log_err("piid on val-type(%d) not bool", val->type);
        } else {
            ac_set_value_t ac_val = {
                .type = val->type,
                .val_bool = val->u
            };
            ret = ac_set_command_status(AC_CMD_SELF_CLEAN, ac_val);
        }
        break;
    case AC_PIID_HEAT:
        if (val->type != XIOT_PROPERTY_TYPE_BOOL) {
            hal_log_err("piid on val-type(%d) not bool", val->type);
        } else {
            ac_set_value_t ac_val = {
                .type = val->type,
                .val_bool = val->u
            };
            if (get_ac_idu_type() == XF_IDU_WALL_MOUNTED_ONLY_COOL) {
                break;
            }
            ret = ac_set_command_status(AC_CMD_AUXILIARY_HEAT, ac_val);
        }
        break;
    case AC_PIID_DIGITAL_DISPLAY:
        if (val->type != XIOT_PROPERTY_TYPE_BOOL) {
            hal_log_err("piid on val-type(%d) not bool", val->type);
        } else {
            ac_set_value_t ac_val = {
                .type = val->type,
                .val_bool = val->u
            };
            ret = ac_set_command_status(AC_CMD_DISPLAY, ac_val);
        }
        break;
    default:
        break;
    }

    if (ret == 0) {
        // char xid[21];
        // xcp_client_get_packet_id(g_client_ctx, xid);
        // xiot_prop_info_t info;
        // info.siid = siid;
        // info.piid = piid;
        // info.did = global_did_get();

        // cJSON *prop_report = xiot_property_change_message_create(xid, &info, val, 1);
        // xcp_client_send(g_client_ctx, prop_report);
        // cJSON_Delete(prop_report);
    } else {
        result->status = -1;
        result->description = "设备暂不支持该功能";
    }
}

#define TIMER_DEFAULT_NAME      "timer"
static void timer_combination_write(int piid, xiot_props_t *props)
{
    uint32_t timestamp_sec = 0;
    bool on_off = false;
    bool valid = false;
    uint32_t countdown_sec = 0;
    hal_log_debug("prop_cnt: %d", props->prop_cnt);
    for (int i = 0; i < props->prop_cnt; i++) {
        xiot_prop_info_t *info = props->infos + i;
        xiot_prop_val_t *val = props->vals + i;
        if (info->piid == AC_PIID_TIME) {
            if (val->type == XIOT_PROPERTY_TYPE_NUMBER) {
                hal_log_err("piid on val-type(%d) not uint32_t: %f", val->type, val->f);
                timestamp_sec = (uint32_t)val->f;
            }
        } else if (info->piid == AC_PIID_SWITCH) {
            if (val->type == XIOT_PROPERTY_TYPE_BOOL) {
                hal_log_err("piid on val-type(%d) not bool: %d", val->type, val->u);
                on_off = val->u;
            }
        } else if (info->piid == AC_PIID_VAL) {
            if (val->type == XIOT_PROPERTY_TYPE_BOOL) {
                hal_log_err("piid on val-type(%d) not bool: %d", val->type, val->u);
                valid = val->u;
            }
        } else if (info->piid == AC_PIID_COUNTDOWN) {
            if (val->type == XIOT_PROPERTY_TYPE_NUMBER) {
                hal_log_err("piid on val-type(%d) not uint32_t: %f", val->type, val->f);
                countdown_sec = (uint32_t)val->f;
            }
        }
    }
    hal_log_err("timestamp_sec: %d, on_off: %d, valid: %d, countdown_sec: %d", timestamp_sec, on_off, valid, countdown_sec);
    air_conditioner_set_timer(piid, timestamp_sec, countdown_sec, on_off, valid);
}

static void device_timer_write(const char *id, int siid, int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)
{
    if ((piid == AC_PIID_COUNTDOWN_TIMER) || (piid < AC_PIID_TIMER_MAX)) {
        if (val->type != XIOT_PROPERTY_TYPE_COMBINATION) {
            result->status = -1;
            result->description = "property type error";
            return;
        } else {
            xiot_props_t *props = val->p;
            timer_combination_write(piid, val->p);           
        }
    } else {
        result->status = -1;
        result->description = "ssid not support";
        return;
    }

    char xid[21];
    xcp_client_get_packet_id(g_client_ctx, xid);
    xiot_prop_info_t info;
    info.siid = siid;
    info.piid = piid;
    info.did = global_did_get();

    cJSON *prop_report = xiot_property_change_message_create(xid, &info, val, 1);
    xcp_client_send(g_client_ctx, prop_report);
    cJSON_Delete(prop_report);
}

static void _write_prop(void *client, const char *id, xiot_query_write_prop_params_t *write_prop_params, void *param)
{
    xiot_prop_result_t *result = calloc(write_prop_params->prop_cnt, sizeof(xiot_prop_result_t));
    for (int i = 0; i < write_prop_params->prop_cnt; i++) {
        result[i].status = 0;
        result[i].description = "OK";
        xiot_prop_info_t *info = write_prop_params->info + i;
        xiot_prop_val_t *val = write_prop_params->vals + i;
        if (info->siid == AC_SRV_CONTROL) {
            device_contorl_write(id, info->siid, info->piid, val, result + i);
        } else if (info->siid == AC_SRV_TIMER) {
            device_timer_write(id, info->siid, info->piid, val, result + i);
        }
    }

    cJSON *write_result = xiot_property_write_result_iq_create(id, write_prop_params->info, result, write_prop_params->prop_cnt);
    xcp_client_send(client, write_result);
    free(result);
    cJSON_Delete(write_result);
    ac_send_protocol();
}

static void device_prop_read_result(const char *id, int siid, int piid, xiot_prop_result_t *result)
{
    switch (piid) {
    case AC_PIID_POWER:
        ac_get_status(AC_CMD_POWER, result);
        break;
    case AC_PIID_MODE:
        ac_get_status(AC_CMD_MODE, result);
        break;
    case AC_PIID_TARGET_TEMP:
        ac_get_status(AC_CMD_TARGET_TEMP, result);
        break;
    case AC_PIID_FAN_LEVEL:
        ac_get_status(AC_CMD_FAN_LEVEL, result);
        break;
    case AC_PIID_FAN_HORI:
        ac_get_status(AC_CMD_SWING_HORIZONTAL, result);
        break;
    case AC_PIID_FAN_VERT:
        ac_get_status(AC_CMD_SWING_VERTICAL, result);
        break;
    case AC_PIID_STRONG:
        ac_get_status(AC_CMD_STRONG_MODE, result);
        break;
    case AC_PIID_SLEEP:
        ac_get_status(AC_CMD_SLEEP, result);
        break;
    case AC_PIID_ECO:
        ac_get_status(AC_CMD_ECO_MODE, result);
        break;
    case AC_PIID_CLEAN:
        ac_get_status(AC_CMD_HEALTH_MODE, result);
        break;
    case AC_PIID_HEAT:
        ac_get_status(AC_CMD_AUXILIARY_HEAT, result);
        break;
    case AC_PIID_DIGITAL_DISPLAY:
        ac_get_status(AC_CMD_DISPLAY, result);
        break;
    case AC_PIID_EXCEPTION:
        result->val.u = 0;
        result->val.type = XIOT_PROPERTY_TYPE_UINT16;
        break;
    default:
        break;    
    }
}

static void wifi_conn_prop_read(const char *id, int siid, int piid, xiot_prop_result_t *result)
{
    switch (piid) {
    case AC_PIID_IPV4_ADDR:
        char addr[32];
        wifi_manager_get_ip(addr, sizeof(addr));
        result->val.s = strdup(addr);
        result->val.type = XIOT_PROPERTY_TYPE_STRING;
        break;
    case AC_PIID_IPV4_SUBNET_MASK:
        char submask[32];
        wifi_manager_get_netmask(submask, sizeof(submask));
        result->val.s = strdup(submask);
        result->val.type = XIOT_PROPERTY_TYPE_STRING;
        break;
    case AC_PIID_MAC_ADDR:
        char mac[32];
        wifi_manager_get_mac(mac, sizeof(mac));
        result->val.s = strdup(mac);
        result->val.type = XIOT_PROPERTY_TYPE_STRING;
        break;
    case AC_PIID_RSSI:
        result->val.i = wifi_manager_get_rssi();
        result->val.type = XIOT_PROPERTY_TYPE_INT8;
        break;
    default:
        break;
    }
}

static void timer_prop_read(const char *id, int siid, int piid, xiot_prop_result_t *result)
{
    timer_prop_t *timer_prop = air_conditioner_get_timer(piid);
    if (!timer_prop) {
        goto failed;
    }
    if (timer_prop->is_countdown) {
        xiot_props_t *props = (xiot_props_t *)calloc(1, sizeof(xiot_props_t));
        if (!props) {
            hal_log_err("malloc props failed\r\n");
            goto failed;
        }
        props->prop_cnt = COUNTDOWN_COMBINATION_NUM;
        props->infos = (xiot_prop_info_t *)calloc(COUNTDOWN_COMBINATION_NUM, sizeof(xiot_prop_info_t));
        if (!props->infos) {
            hal_log_err("malloc props->infos fail \r\n");
            free(props);
            goto failed;
        }
        props->vals = (xiot_prop_val_t *)calloc(COUNTDOWN_COMBINATION_NUM, sizeof(xiot_prop_val_t));
        if (!props->vals) {
            hal_log_err("malloc props->vals fail \r\n");
            free(props->infos);
            free(props);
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

        result->val.type = XIOT_PROPERTY_TYPE_COMBINATION;
        result->val.p = props;
        return;
    } else {
        xiot_props_t *props = (xiot_props_t *)calloc(1, sizeof(xiot_props_t));
        if (!props) {
            hal_log_err("malloc props failed\r\n");
            goto failed;
        }
        props->prop_cnt = TIMER_COMBINATION_NUM;
        props->infos = (xiot_prop_info_t *)calloc(TIMER_COMBINATION_NUM, sizeof(xiot_prop_info_t));
        if (!props->infos) {
            hal_log_err("malloc props->infos fail \r\n");
            free(props);
            goto failed;
        }
        props->vals = (xiot_prop_val_t *)calloc(TIMER_COMBINATION_NUM, sizeof(xiot_prop_val_t));
        if (!props->vals) {
            hal_log_err("malloc props->vals fail \r\n");
            free(props->infos);
            free(props);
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

        result->val.type = XIOT_PROPERTY_TYPE_COMBINATION;
        result->val.p = props;
        return;
    }

failed:
    result->status = -1;
    result->description = "timer get failed";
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

static inline void read_result_release(xiot_prop_result_t *result, int result_cnt)
{
    for (int i = 0; i < result_cnt; i++) {
        if (result[i].val.type == XIOT_PROPERTY_TYPE_COMBINATION) {
            xiot_props_t *p = result[i].val.p;
            for (int i = 0; i < p->prop_cnt; i++) {
                // xiot_prop_val_t *v = p->vals + i;
                // xiot_props_t *prop = v->p;
                // read_result_release(v, prop->prop_cnt);
            }
            free(p->infos);
            free(p->vals);
            free(p);
            return;
        }
        if (result[i].val.type == XIOT_PROPERTY_TYPE_STRING) {
            free(result[i].val.s);
        }
    }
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
void device_prop_air_conditioner_notify(void *user_data)
{
    xiot_prop_info_t *infos = calloc(PROP_AC_NOTIFY_SIZE_MAX, sizeof(xiot_prop_info_t));
    xiot_prop_val_t *vals = calloc(PROP_AC_NOTIFY_SIZE_MAX, sizeof(xiot_prop_val_t));
    for (int i = 0; i < PROP_AC_NOTIFY_SIZE_MAX; i++) {
        infos[i].did = global_did_get();
        infos[i].siid = AC_SRV_CONTROL;
        infos[i].piid = i + 1;
        device_prop_read_val(infos[i].piid, &vals[i]);
    }
    char ids[21];
    xcp_client_get_packet_id(g_client_ctx, ids);
    cJSON *prop_notify = xiot_property_notify_message_create(ids, infos, vals, PROP_AC_NOTIFY_SIZE_MAX);
    xcp_client_send(g_client_ctx, prop_notify);
    cloud_property_val_release(vals);
    free(infos);
    free(vals);
    cJSON_Delete(prop_notify);
}

void device_timer_notify(void) 
{
    xiot_prop_info_t *infos = calloc(AC_PIID_TIMER_MAX, sizeof(xiot_prop_info_t));
    xiot_prop_val_t *vals = calloc(AC_PIID_TIMER_MAX, sizeof(xiot_prop_val_t));
}


static void _read_prop(void *client, const char *id, xiot_query_read_prop_params_t *read_prop_params, void *param)
{
    xiot_prop_result_t *result = calloc(read_prop_params->prop_cnt, sizeof(xiot_prop_result_t));
    hal_log_info("%d", read_prop_params->prop_cnt);
    // 更新本地状态
    ac_query_status();
    for(int i = 0; i < read_prop_params->prop_cnt; i++) {
        xiot_prop_info_t *info = read_prop_params->info + i;
        int siid = info->siid;
        int piid = info->piid;
        if ((siid == AC_SRV_DEV_INFO) && (piid == AC_PROP_FIRM)) {
            (result + i)->val.type = XIOT_PROPERTY_TYPE_STRING;
            (result + i)->val.s = strdup(FIRM_VERSION);
        } else if ((siid == AC_SRV_DEV_INFO) && (piid == AC_PROP_OEM)) {
            (result + i)->val.type = XIOT_PROPERTY_TYPE_STRING;
            (result + i)->val.s = strdup(OEM_ID);
        } else if ((siid == AC_SRV_DEV_INFO) && (piid == AC_PROP_HW_VERSION)) {
            (result + i)->val.type = XIOT_PROPERTY_TYPE_STRING;
            (result + i)->val.s = strdup(HARDWARE_VERSION);
        }
        if (siid == AC_SRV_WIFI_CONNECTIVITY) {
            wifi_conn_prop_read(id, siid, piid, result + i);
        }
        if (siid == AC_SRV_TIMER) {
            timer_prop_read(id, siid, piid, result + i);
        }
        if (siid == AC_SRV_CONTROL) {
            device_prop_read_result(id, siid, piid, result + i);

        }
    }
    cJSON *read_result = xiot_property_read_result_iq_create(id, read_prop_params->info, result, read_prop_params->prop_cnt);
    xcp_client_send(client, read_result);
    read_result_release(result, read_prop_params->prop_cnt);
    free(result);
    cJSON_Delete(read_result);
}

static xiot_prop_val_t *find_action_piid(xiot_action_t *action, int piid, int type)
{
    for (int i = 0; i < action->arg_cnt; i ++) {
        xiot_prop_arg_t *arg = action->args + i;
        if (arg->info.piid == piid) {
            if (arg->val_cnt <= 0) {
                hal_log_err("(%d.%d.%d) arg->val_cnt=%d, exit", i, piid, type, arg->val_cnt);
                return NULL;
            }
            xiot_prop_val_t *val = arg->vals;
            if (val->type != type) {
                hal_log_err("(%d.%d.%d) arg->val_type=%d, not type(%d)", i, piid, type, val->type, type);
                return NULL;
            }
            return arg->vals;
        }
    }
    return NULL;
}

static char *g_ota_firm_ver = NULL;
static void cloud_ota_state_report(void *usr_dat, int ota_state, int percent)
{
    xiot_prop_arg_t args[2];
    xiot_prop_val_t vals[2];
    args[0].info.piid = AC_PIID_OTA_DID;
    args[0].vals = &vals[0];
    args[0].val_cnt = 1;
    vals[0].type = XIOT_PROPERTY_TYPE_STRING;
    vals[0].s = global_did_get();

    args[1].vals = &vals[1];
    args[1].val_cnt = 1;

    int eiid;
    switch (ota_state) {
    case OTA_STATE_FAIL: {
        eiid = AC_EIID_OTA_FAIL;
        args[1].info.piid = AC_PIID_OTA_CODE;
        vals[1].type = XIOT_PROPERTY_TYPE_UINT8;
        vals[1].u = -1;
    } break;
    case OTA_STATE_IN_PROGRESS: {
        eiid = AC_EIID_OTA_PROGRESS;
        args[1].info.piid = AC_PIID_PROGRESS;
        vals[1].type = XIOT_PROPERTY_TYPE_UINT8;
        vals[1].u = percent;
    } break;
    case OTA_STATE_SUCCESS: {
        eiid = AC_EIID_OTA_SUCCESS;
        args[1].info.piid = AC_PIID_UPDATE_FIRM;
        vals[1].type = XIOT_PROPERTY_TYPE_STRING;
        vals[1].s = g_ota_firm_ver;
    } break;
    default:
        return;
    }

    char id[21];
    xcp_client_get_packet_id(g_client_ctx, id);
    cJSON *evt = xiot_event_occurred_message_create(id, global_did_get(), AC_SRV_OTA, eiid, args, 2);
    xcp_client_send(g_client_ctx, evt);
    cJSON_Delete(evt);
}
static const char *ac_check_ota(xiot_props_t *p, char *md5)
{
    int firm_ver = 0;
    for (int i = 0; i < p->prop_cnt; i++) {
        if (p->infos[i].piid == AC_PIID_UPDATE_FIRM) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                hal_log_err("piid(%d)->firm_ver val_type(%d) not string", AC_PIID_UPDATE_FIRM, p->vals[i].type);
                return NULL;
            }
            if (!strcmp(FIRM_VERSION, p->vals[i].s)) {
                hal_log_err("ota firm version is the same, ignored!");
                return NULL;
            }
            firm_ver = 1;
            if (g_ota_firm_ver)
                free(g_ota_firm_ver);
            g_ota_firm_ver = strdup(p->vals[i].s);
            break;
        } else if (p->infos[i].piid == AC_PIID_MD5) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                hal_log_err("piid(%d)->firm_ver val_type(%d) not string", AC_PIID_MD5, p->vals[i].type);
                return NULL;
            }
            if (strlen(p->vals[i].s) == OTA_MD5_STRING_LEN) {
                strncpy(md5, p->vals[i].s, OTA_MD5_STRING_LEN);
            }
        }
    }

    if (!firm_ver) {
        hal_log_err("not find firm version info, ota fail!");
        return NULL;
    }

    for (int i = 0; i < p->prop_cnt; i++) {
        if (p->infos[i].piid == AC_PIID_URL) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                hal_log_err("piid(%d)->firm_url val_type(%d) not string", AC_PIID_URL, p->vals[i].type);
                return NULL;
            }
            return p->vals[i].s;
        }
    }

    hal_log_err("not find firm url info, ota fail!");
    return NULL;
}

static void _action_out(void *client, const char *id, xiot_query_action_params_t *action_in, void *param)
{
    xiot_action_result_t *result = calloc(action_in->action_cnt, sizeof(xiot_action_result_t));
    
    for (int i = 0; i < action_in->action_cnt; i++) {
        result[i].status = 0;
        result[i].description = NULL;
        result[i].action.arg_cnt = 0;
        result[i].action.args = NULL;
        result[i].action.info = action_in->actions[i].info;

        xiot_action_t *action = action_in->actions + i;
        int siid = action->info.siid;
        int piid = action->info.aiid;
        const char *did = action->info.did;
        if (siid == AC_SRV_OTA) {
            xiot_prop_val_t *v_firminfo = find_action_piid(action, AC_PIID_FIRM_INFO, XIOT_PROPERTY_TYPE_COMBINATION);
            xiot_prop_val_t *v_did = find_action_piid(action, AC_PIID_OTA_DID, XIOT_PROPERTY_TYPE_STRING);
            if (!v_firminfo || !v_did) {
                result[i].status = -1;
                result[i].description = "firm info or did is empty";
            } else if (strcmp(v_did->s, global_did_get())) {
                result[i].status = -1;
                result[i].description = "did not match";
            } else {
                char md5[OTA_MD5_STRING_LEN] = {0};
                const char *url = ac_check_ota(v_firminfo->p, md5);
                
                if (url) ota_start(url, cloud_ota_state_report, md5, NULL);
            }
        }
    }
    cJSON *action_out = xiot_action_result_iq_create(id, result, action_in->action_cnt);
    xcp_client_send(client, action_out);
    free(result);
    cJSON_Delete(action_out);
}

static void _get_children(void *client, const char *id, void *param)
{
    int dev_cnt = 0;
    xiot_dev_summary_t *summarys = NULL;
    char *name_buf = NULL;

    cJSON *get_child = xiot_get_children_result_iq_create(id, summarys, dev_cnt);
    xcp_client_send(client, get_child);
    cJSON_Delete(get_child);

    if (summarys) {
        free(summarys);
    }
    if (name_buf) {
        free(name_buf);
    }
}
#include "voice.h"
static void xcp_msg(void *ctx, xiot_cloud_msg_t *msg, void *param)
{
    hal_log_info("[%s:%d] xcp_msg(%d)", __func__, __LINE__, msg->type);
    switch (msg->type) {
    case XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP:
        // 记录set-properties接收时间
#if VOICE_TRANSMISSION_TIMING_FLAG
        transmission_timing_record_set_properties();
#endif
        _write_prop(ctx, msg->id, &msg->write_prop, param);
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_READ_PROP:
        _read_prop(ctx, msg->id, &msg->read_prop, param);
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS:
        _action_out(ctx, msg->id, &msg->action_invoke, param);
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_READ_CHILDS:
        _get_children(ctx, msg->id, param);
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY:
        if (msg->get_key.access_key != NULL) {
            device_accesskey_info_set(msg->get_key.access_key);
            hal_log_info("accessKey: %s", msg->get_key.access_key);
            uint8_t output[16];
            char device_token[33];
            mbedtls_md5((const unsigned char *)msg->get_key.access_key, strlen(msg->get_key.access_key), output);
            for (int i = 0; i < 16; i++) {
                sprintf(&device_token[i * 2], "%02x", output[i]);
            }
            device_token[32] = '\0';
            hal_log_info("device Token: %s", device_token);
            global_device_token_set(device_token);
            
            event_manager_post_event(APP_EVENT_DEVICE_TOKEN_SUCCEED, NULL, 0, portMAX_DELAY);
        }
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_SET_ACCESS_KEY:
        break;
    case XIOT_MSG_TYPE_MESSAGE_DEV_BIND:
        if (!strcmp(msg->dev_bind_unbind.did, global_did_get())) {
            int ret = set_bind_user(msg->dev_bind_unbind.ownerId);
            if (ret == 0) {
                hal_log_info("dev bind: user_id(%s)", msg->dev_bind_unbind.ownerId);
            } else {
                hal_log_info("dev bind failed");
            }
        }
        break;
    case XIOT_MSG_TYPE_MESSAGE_DEV_UNBIND:
        if (!strcmp(msg->dev_bind_unbind.did, global_did_get())) {
            hal_log_info("device unbind!");
            char user_id[256];
            int ret = get_bind_user(user_id);
            if (ret != 0) {
                hal_log_warn("dev not bind! ingnore");
            } else if (strcmp(msg->dev_bind_unbind.ownerId, user_id)) {
                hal_log_warn("unbind user_id not match, ingnore");
            } else {
                ac_control_buzzer(BUZZER_SOUND_TWICE);
                system_factory();
            }
        }
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_START_TRANSMISSION:
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_STOP_TRANSMISSION:
        // 记录接收到stop-transmission结果的时间（这是对我们发送的stop-transmission的响应）
        hal_log_info("Received stop-transmission result");
        // 记录stop-transmission响应时间（时间点2）
#if VOICE_TRANSMISSION_TIMING_FLAG
        transmission_timing_record_stop_response();
#endif
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_GET_TIMESTAMP:
        // 计算时间
        if (msg->get_timestamp.receive != NULL && msg->get_timestamp.transmit != NULL) {
            uint64_t receive_time = strtoull(msg->get_timestamp.receive, NULL, 10);
            uint64_t transmit_time = strtoull(msg->get_timestamp.transmit, NULL, 10);
            timestamp_calc(receive_time, transmit_time);
        }
        break;
    case XIOT_MSG_TYPE_IQ_ERROR:
        if (strcmp(msg->id, "111") == 0) {
            audio_start_error();
        }
        break;
    default:
        break;
    }
}


void *cloud_start(xcp_connect_evt_cb_t connect_cb, const char *url, const char *did, const char *dev_crt, const char *dev_key, const char *dev_type)
{

    if (dev_crt == NULL || dev_key == NULL || dev_type == NULL) {
        return NULL;
    }
    void *client_ctx = xcp_client_new(did, dev_type, dev_crt, dev_key);

    xcp_client_set_url(client_ctx, url, 0);
    xcp_client_register_notify(client_ctx, xcp_msg, connect_cb, client_ctx);

    xcp_client_start(client_ctx);

    g_client_ctx = client_ctx;
    return client_ctx;
}

void cloud_stop(void *ctx)
{
    xcp_client_stop(ctx);
    xcp_client_delete(ctx);
    g_client_ctx = NULL;
}