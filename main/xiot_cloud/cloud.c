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
#include "event_definitions.h"
#include "ota.h"
#include "mbedtls/md5.h"
#include "wifi_manager.h"
#include "timestamp_calc.h"
#include "air_conditioner_timer.h"
#include "hal_err.h"
#include "spec_protocol.h"
#include "xmodem_ota.h"
#include "resource_download.h"
#include "version.h"


#define DEV_CERT_MAX            (1024)
#define DEV_PRIVATE_KEY_MAX     (512)
#define URL_MAX_LEN             (256)

#define BUFFER_MAX              (DEV_CERT_MAX+DEV_PRIVATE_KEY_MAX+URL_MAX_LEN)


static void *g_client_ctx = NULL;


static int32_t __prop_notify_all_time = 0;
#if 0
void first_req_notfy_all_check(int sec)
{
    if (__prop_notify_all_time <= 0) {
        __prop_notify_all_time = sec;
    }
}
#endif

void req_notify_all(int sec)
{
    hal_log_debug(">>>>> next prop notify all time sec: %d", __prop_notify_all_time);
    if (__prop_notify_all_time > 0) {
        __prop_notify_all_time -= sec;
    }
    if (iot_cloud_is_connected() && __prop_notify_all_time <= 0 ) {
        protocol_req_notify_all();    
        __prop_notify_all_time = 60; //1m retry
    }
}

void reset_req_notify_all_timeout(int32_t timeout_sec)
{
    __prop_notify_all_time = timeout_sec;
}

void cloud_info_delete(void)
{
    set_bind_user(NULL);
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
        if (info->piid == XIOT_PIID_TIME) {
            if (val->type == XIOT_PROPERTY_TYPE_INT32) {
                hal_log_info("piid on val-type(%d) not uint32_t: %i", val->type, val->i);
                timestamp_sec = val->i;
            }
        } else if (info->piid == XIOT_PIID_SWITCH) {
            if (val->type == XIOT_PROPERTY_TYPE_BOOL) {
                hal_log_info("piid on val-type(%d) not bool: %d", val->type, val->u);
                on_off = val->u;
            }
        } else if (info->piid == XIOT_PIID_VAL) {
            if (val->type == XIOT_PROPERTY_TYPE_BOOL) {
                hal_log_info("piid on val-type(%d) not bool: %d", val->type, val->u);
                valid = val->u;
            }
        } else if (info->piid == XIOT_PIID_COUNTDOWN) {
            if (val->type == XIOT_PROPERTY_TYPE_INT32) {
                hal_log_info("piid on val-type(%d) not uint32_t: %i", val->type, val->i);
                countdown_sec = val->i;
            }
        }
    }
    hal_log_info("timestamp_sec: %d, on_off: %d, valid: %d, countdown_sec: %d", timestamp_sec, on_off, valid, countdown_sec);
    air_conditioner_set_timer(piid, timestamp_sec, countdown_sec, on_off, valid);
}

void device_timer_write(const char *id, int siid, int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)
{
    if ((piid == XIOT_PIID_COUNTDOWN_TIMER) || (piid < XIOT_PIID_TIMER_MAX)) {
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

    char xid[XIOT_CLOUD_MSG_ID_STRING_SIZE];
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
    protocol_prop_write(id, write_prop_params);
}

#if 0
static void wifi_conn_prop_read(const char *id, int siid, int piid, xiot_prop_result_t *result)
{
    switch (piid) {
    case XIOT_PIID_IPV4_ADDR:
        char addr[32];
        wifi_manager_get_ip(addr, sizeof(addr));
        result->val.s = strdup(addr);
        result->val.type = XIOT_PROPERTY_TYPE_STRING;
        break;
    case XIOT_PIID_IPV4_SUBNET_MASK:
        char submask[32];
        wifi_manager_get_netmask(submask, sizeof(submask));
        result->val.s = strdup(submask);
        result->val.type = XIOT_PROPERTY_TYPE_STRING;
        break;
    case XIOT_PIID_MAC_ADDR:
        char mac[32];
        wifi_manager_get_mac(mac, sizeof(mac));
        result->val.s = strdup(mac);
        result->val.type = XIOT_PROPERTY_TYPE_STRING;
        break;
    case XIOT_PIID_RSSI:
        result->val.i = wifi_manager_get_rssi();
        result->val.type = XIOT_PROPERTY_TYPE_INT8;
        break;
    default:
        break;
    }
}
#endif

void timer_prop_read(const char *id, int siid, int piid, xiot_prop_result_t *result)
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
        props->infos[TIMER_COMBINATION_TIME].piid = XIOT_PIID_TIME;
        props->vals[TIMER_COMBINATION_TIME].type = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[TIMER_COMBINATION_TIME].u = timer_prop->timestamp_sec;

        props->infos[TIMER_COMBINATION_SWITCH].piid = XIOT_PIID_SWITCH;
        props->vals[TIMER_COMBINATION_SWITCH].type = XIOT_PROPERTY_TYPE_BOOL;
        props->vals[TIMER_COMBINATION_SWITCH].u = timer_prop->on_off;

        props->infos[TIMER_COMBINATION_VAL].piid = XIOT_PIID_VAL;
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

static void _read_prop(void *client, const char *id, xiot_query_read_prop_params_t *read_prop_params, void *param)
{
    // xiot_prop_result_t *result = calloc(read_prop_params->prop_cnt, sizeof(xiot_prop_result_t));
    // hal_log_info("%d", read_prop_params->prop_cnt);

    // for(int i = 0; i < read_prop_params->prop_cnt; i++) {
    //     xiot_prop_info_t *info = read_prop_params->info + i;
    //     int siid = info->siid;
    //     int piid = info->piid;
    //     if ((siid == XIOT_SRV_DEV_INFO) && (piid == XIOT_PROP_FIRM)) {
    //         (result + i)->val.type = XIOT_PROPERTY_TYPE_STRING;
    //         (result + i)->val.s = strdup(FIRM_VERSION);
    //     } else if ((siid == XIOT_SRV_DEV_INFO) && (piid == XIOT_PROP_OEM)) {
    //         (result + i)->val.type = XIOT_PROPERTY_TYPE_STRING;
    //         (result + i)->val.s = strdup(OEM_ID);
    //     } else if ((siid == XIOT_SRV_DEV_INFO) && (piid == XIOT_PROP_HW_VERSION)) {
    //         (result + i)->val.type = XIOT_PROPERTY_TYPE_STRING;
    //         (result + i)->val.s = strdup(HARDWARE_VERSION);
    //     }
    //     if (siid == XIOT_SRV_WIFI_CONNECTIVITY) {
    //         wifi_conn_prop_read(id, siid, piid, result + i);
    //     }
    //     if (siid == XIOT_SRV_TIMER) {
    //         timer_prop_read(id, siid, piid, result + i);
    //     }
        
    // }
    // cJSON *read_result = xiot_property_read_result_iq_create(id, read_prop_params->info, result, read_prop_params->prop_cnt);
    // xcp_client_send(client, read_result);
    // read_result_release(result, read_prop_params->prop_cnt);
    // free(result);
    // cJSON_Delete(read_result);

    protocol_prop_read(id, read_prop_params);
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
void cloud_ota_state_report(void *usr_dat, int ota_state, int result, int percent)
{
    xiot_prop_arg_t args[2];
    xiot_prop_val_t vals[2];
    args[0].info.piid = XIOT_PIID_OTA_DID;
    args[0].vals = &vals[0];
    args[0].val_cnt = 1;
    vals[0].type = XIOT_PROPERTY_TYPE_STRING;
    vals[0].s = (char *)global_did_get();

    args[1].vals = &vals[1];
    args[1].val_cnt = 1;

    int eiid;
    switch (ota_state) {
    case OTA_STATE_FAIL: {
        eiid = XIOT_EIID_OTA_FAIL;
        args[1].info.piid = XIOT_PIID_OTA_CODE;
        vals[1].type = XIOT_PROPERTY_TYPE_UINT8;
        vals[1].u = result;
    } break;
    case OTA_STATE_IN_PROGRESS: {
        eiid = XIOT_EIID_OTA_PROGRESS;
        args[1].info.piid = XIOT_PIID_PROGRESS;
        vals[1].type = XIOT_PROPERTY_TYPE_UINT8;
        vals[1].u = percent;
    } break;
    case OTA_STATE_SUCCESS: {
        eiid = XIOT_EIID_OTA_SUCCESS;
        args[1].info.piid = XIOT_PIID_UPDATE_FIRM;
        vals[1].type = XIOT_PROPERTY_TYPE_STRING;
        vals[1].s = g_ota_firm_ver;
    } break;
    default:
        return;
    }

    char id[XIOT_CLOUD_MSG_ID_STRING_SIZE];
    xcp_client_get_packet_id(g_client_ctx, id);
    cJSON *evt = xiot_event_occurred_message_create(id, global_did_get(), XIOT_SRV_OTA, eiid, args, 2);
    xcp_client_send(g_client_ctx, evt);
    cJSON_Delete(evt);
}
#if 0
static const char *xiot_check_ota_props(xiot_props_t *p, char *md5)
{
    int firm_ver = 0;
    for (int i = 0; i < p->prop_cnt; i++) {
        if (p->infos[i].piid == XIOT_PIID_UPDATE_FIRM) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                hal_log_err("piid(%d)->firm_ver val_type(%d) not string", XIOT_PIID_UPDATE_FIRM, p->vals[i].type);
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
        } else if (p->infos[i].piid == XIOT_PIID_MD5) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                hal_log_err("piid(%d)->firm_ver val_type(%d) not string", XIOT_PIID_MD5, p->vals[i].type);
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
        if (p->infos[i].piid == XIOT_PIID_URL) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                hal_log_err("piid(%d)->firm_url val_type(%d) not string", XIOT_PIID_URL, p->vals[i].type);
                return NULL;
            }
            return p->vals[i].s;
        }
    }

    hal_log_err("not find firm url info, ota fail!");
    return NULL;
}
#endif

static void _action_out(void *client, const char *id, xiot_query_action_params_t *action_in, void *param)
{
    // xiot_action_result_t *result = calloc(action_in->action_cnt, sizeof(xiot_action_result_t));
    
    // for (int i = 0; i < action_in->action_cnt; i++) {
    //     result[i].status = 0;
    //     result[i].description = NULL;
    //     result[i].action.arg_cnt = 0;
    //     result[i].action.args = NULL;
    //     result[i].action.info = action_in->actions[i].info;

    //     xiot_action_t *action = action_in->actions + i;
    //     int siid = action->info.siid;
    //     int piid = action->info.aiid;
    //     const char *did = action->info.did;
    //     if (siid == XIOT_SRV_OTA) {
    //         xiot_prop_val_t *v_firminfo = find_action_piid(action, XIOT_PIID_FIRM_INFO, XIOT_PROPERTY_TYPE_COMBINATION);
    //         xiot_prop_val_t *v_did = find_action_piid(action, XIOT_PIID_OTA_DID, XIOT_PROPERTY_TYPE_STRING);
    //         if (!v_firminfo || !v_did) {
    //             result[i].status = -1;
    //             result[i].description = "firm info or did is empty";
    //         } else if (strcmp(v_did->s, global_did_get())) {
    //             result[i].status = -1;
    //             result[i].description = "did not match";
    //         } else {
    //             char md5[OTA_MD5_STRING_LEN] = {0};
    //             const char *url = xiot_check_ota_props(v_firminfo->p, md5);
                
    //             if (url) ota_start(url, cloud_ota_state_report, md5, NULL);
    //         }
    //     }
    // }
    // cJSON *action_out = xiot_action_result_iq_create(id, result, action_in->action_cnt);
    // xcp_client_send(client, action_out);
    // free(result);
    // cJSON_Delete(action_out);

    int i = 0;
#ifndef PROCESS_MUTE_ACTIONS
    if (action_in->action_cnt != 1) {
        hal_log_err("The system can't process more action.");
        xiot_action_result_t *result = calloc(action_in->action_cnt, sizeof(xiot_action_result_t));
        for (i = 0; i < action_in->action_cnt; i++) {
            result[i].status = -1;
            result[i].description = "Not support more action process in one json";
            result[i].action.arg_cnt = 0;
            result[i].action.args = NULL;
            result[i].action.info = action_in->actions[i].info;
        }

        cJSON *action_out = xiot_action_result_iq_create(id, result, action_in->action_cnt);
        xcp_client_send(client, action_out);
        free(result);
        cJSON_Delete(action_out);
        return;
    }
#endif

    xiot_action_result_t *result = calloc(1, sizeof(xiot_action_result_t));
    result[i].status = 0;
    result[i].description = NULL;
    result[i].action.arg_cnt = 0;
    result[i].action.args = NULL;
    result[i].action.info = action_in->actions[i].info;

    xiot_action_t *action = action_in->actions + i;
    int siid = action->info.siid;
    // int piid = action->info.aiid;
    // const char *did = action->info.did;
    if (siid == XIOT_SRV_OTA) {
        xiot_prop_val_t *v_firminfo = find_action_piid(action, XIOT_PIID_FIRM_INFO, XIOT_PROPERTY_TYPE_COMBINATION);
        xiot_prop_val_t *v_did = find_action_piid(action, XIOT_PIID_OTA_DID, XIOT_PROPERTY_TYPE_STRING);

        if (!v_firminfo || !v_did) {
            result[i].status = -1;
        } else if (strcmp(v_did->s, global_did_get())) {
            result[i].status = -1;
            result[i].description = "did not match";
        } else {
            xiot_ota_param_t ota_param = {0};
            int ret = xiot_check_ota_message(v_firminfo->p, &ota_param);
            if (ret == 0) {
                result[i].status = 0;
                result[i].description = "OK";

                if (strcasecmp(ota_param.type, XIOT_PIID_FIRMWARE_TYPE_MODEL_STRING) == 0) {
                    ota_start(ota_param.url, cloud_ota_state_report, ota_param.md5, NULL);
                } else {
                    if (xmodem_ota_is_running()) {
                        result[i].status = -1;
                        result[i].description = "MCU OTA already in progress";
                    } else if (ota_param.fireware_size >= XMODEM_MCU_FIRMWARE_MAX_SIZE) {
                        result[i].status = -1;
                        result[i].description = "MCU Firmware Not supported(fireware_size too large)";
                    } else {
                        char file_path[XMODEM_OTA_FIREWARE_NAME_MAX_LEN] = {0};
                        snprintf(file_path, sizeof(file_path), "%s/%s.bin", DOWNLOAD_FILE_PATH, ota_param.version);
                        
                        xiot_ota_param_t *last_param = calloc(1, sizeof(xiot_ota_param_t));
                        get_info_by_key(KV_MCU_OTA_PARAMS, (char *)last_param, sizeof(xiot_ota_param_t));
                        file_delete_if_exist(last_param->fireware_path);
                        free(last_param);

                        strncpy(ota_param.fireware_path, file_path, sizeof(ota_param.fireware_path));
                        xiot_ota_param_t *param = calloc(1, sizeof(xiot_ota_param_t));
                        memcpy(param, &ota_param, sizeof(ota_param));
                        
                        if (file_download(param->url, param->fireware_path, param->fireware_size, param->md5, NULL) != 0) {
                            result[i].status = -1;
                            result[i].description = "MCU firmware download failed";
                        } else {
                            if (joyinside_calculate_file_crc32(param->fireware_path, param->fireware_size, &param->crc32) != 0) {
                                result[i].status = -1;
                                result[i].description = "calculate crc32 fail";
                            } else {
                                hal_log_info("start ota: version=%s, md5=%s, crc32=0x%x", param->version, param->md5, param->crc32);
                                xmodem_ota_start_at_protocol(param);
                            }
                        }
                        if (set_info_by_key(KV_MCU_OTA_PARAMS, (char *)&ota_param, sizeof(ota_param)) != HAL_ERR_OK) {
                            hal_log_err("set mcu ota params fail");
                        }
                    }
                }
            } else {
                result[i].status = -1;
                result[i].description = "check ota message error";
            }
        }
    } else {
        protocol_invoke_action(id, action_in);
        free(result);
        return;
    }

    hal_log_debug(">>>>>>>>>>> ota action out");
    cJSON *action_out = xiot_action_result_iq_create(id, result, action_in->action_cnt);
    // char *action_string = cJSON_Print(action_out);
    // if (action_string) {
    //     hal_log_debug("self_action_out: %s\n", action_string);
    //     cJSON_free(action_string);
    // }
    xcp_client_send(client, action_out);
    cJSON_Delete(action_out);

    free(result);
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
            
            event_manager_post_event(SYSTEM_EVENT_XIOT_CLOUD_CONNECTED, NULL, 0, portMAX_DELAY);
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
            }
            system_factory();
        }
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_START_TRANSMISSION:
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_STOP_TRANSMISSION:
        hal_log_info("Received stop-transmission result");
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_GET_TIMESTAMP:
        // 计算时间
        if (msg->get_timestamp.receive != NULL && msg->get_timestamp.transmit != NULL) {
            uint64_t receive_time = strtoull(msg->get_timestamp.receive, NULL, 16);
            uint64_t transmit_time = strtoull(msg->get_timestamp.transmit, NULL, 16);
            timestamp_calc(receive_time, transmit_time);
        }
        break;
    case XIOT_MSG_TYPE_IQ_ERROR:
        // if (strcmp(msg->id, "111") == 0) {
        //     audio_start_error();
        // }
        break;
    default:
        break;
    }
}

static char *_g_cloud_buffer = NULL;

int cloud_start(xcp_connect_evt_cb_t connect_cb)
{
    cloud_disconnect();
    int ret = HAL_OK;

    

    memset(_g_cloud_buffer, 0x00, BUFFER_MAX);
    char *cert = _g_cloud_buffer;
    char *psk = _g_cloud_buffer + DEV_CERT_MAX;
    char *access_url = _g_cloud_buffer + (DEV_CERT_MAX + DEV_PRIVATE_KEY_MAX);

    if (get_info_by_key(KV_DEV_CERT, cert, DEV_CERT_MAX) != HAL_OK) {
        hal_log_warn("Can't get the cert in flash.");
        ret = HAL_ERR_NOT_INIT;
        goto iot_cloud_connect_end;
    }

    if (get_info_by_key(KV_DEV_PRIVATE_KEY, psk, DEV_PRIVATE_KEY_MAX) != HAL_OK) {
        hal_log_warn("Can't find the private key in flash.");
        ret = HAL_ERR_NOT_INIT;
        goto iot_cloud_connect_end;
    }

    if (get_info_by_key(KV_ACCESS_POINT_URL, access_url, URL_MAX_LEN) != HAL_OK) {
        hal_log_warn("Can't find the access point url in flash");
        ret = HAL_ERR_NOT_INIT;
        goto iot_cloud_connect_end;
    }

    int pid = 0;
    if (get_info_by_key(KV_DEV_PID, (char *)&pid, sizeof(pid)) != HAL_OK) {
        hal_log_warn("Can't find the pid in flash");
        ret = HAL_ERR_NOT_INIT;
        goto iot_cloud_connect_end;
    }

    uint8_t feature_version = 0;
    if (get_info_by_key(KV_DEV_FEATURE_VERSION, (char *)&feature_version, sizeof(feature_version)) != HAL_OK) {
        hal_log_warn("Can't find the model version in flash");
        ret = HAL_ERR_NOT_INIT;
        goto iot_cloud_connect_end;
    }

    g_client_ctx = xcp_client_new(global_did_get(), (char *)&feature_version, cert, psk);
    if (!g_client_ctx) {
        ret = HAL_ERR_NOT_INIT;
        goto iot_cloud_connect_end;
    }
    hal_log_debug(">>> accessurl: %s", access_url);
    hal_log_debug(">>> pid: %d", pid);
    hal_log_debug(">>> feature_version: %d", feature_version);

    snprintf(access_url + strlen(access_url), URL_MAX_LEN - strlen(access_url),
            "/%s/%d/%d", global_did_get(), pid, feature_version);
    hal_log_info("Connect iot cloud url: %s", access_url);

    xcp_client_set_url(g_client_ctx, access_url, 0);
    xcp_client_register_notify(g_client_ctx, xcp_msg, connect_cb, (void *)g_client_ctx);
    xcp_client_start(g_client_ctx);

    ret = HAL_OK;

iot_cloud_connect_end:

    return ret;
}

void cloud_disconnect(void)
{
    if (g_client_ctx) {
        xcp_client_stop(g_client_ctx);
        xcp_client_delete(g_client_ctx);
        g_client_ctx = NULL;
    }    
}

void *get_xcp_client_ctx(void)
{
    return g_client_ctx;
}

int iot_cloud_is_connected(void)
{
    if (g_client_ctx) {
        return xcp_client_is_connected(g_client_ctx);
    }
    return 0;    
}

int iot_cloud_init(void)
{
    _g_cloud_buffer = (char *)malloc(BUFFER_MAX);
    if (_g_cloud_buffer == NULL) {
        hal_log_err("OOM malloc cloud buffer");
        return HAL_ERR_NO_MEM;
    }
    hal_log_debug("iot cloud init start.");
    return HAL_ERR_OK;
}

int iot_cloud_deinit(void)
{
    cloud_disconnect();
    if (_g_cloud_buffer) {
        free(_g_cloud_buffer);
    }
    return HAL_OK;
}