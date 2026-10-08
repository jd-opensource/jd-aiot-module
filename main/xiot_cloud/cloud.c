#include "xcp_client.h"
#include <stddef.h>
#include <stdbool.h>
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
                hal_log_info("piid on val-type(%d) is int32_t: %i", val->type, val->i);
                timestamp_sec = val->i;
            }
        } else if (info->piid == XIOT_PIID_SWITCH) {
            if (val->type == XIOT_PROPERTY_TYPE_BOOL) {
                hal_log_info("piid on val-type(%d) is bool: %d", val->type, val->u);
                on_off = val->u;
            }
        } else if (info->piid == XIOT_PIID_VAL) {
            if (val->type == XIOT_PROPERTY_TYPE_BOOL) {
                hal_log_info("piid on val-type(%d) is bool: %d", val->type, val->u);
                valid = val->u;
            }
        } else if (info->piid == XIOT_PIID_COUNTDOWN) {
            if (val->type == XIOT_PROPERTY_TYPE_INT32) {
                hal_log_info("piid on val-type(%d) is int32_t: %i", val->type, val->i);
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

/**
 * @brief 云端属性写入入口
 *
 * 按 siid 分流：模组本地属性在本函数内直接处理，其余属性打包转发 MCU。
 * 本地处理结果通过 local_result 传入 protocol_prop_write，待 MCU 回复后合并为一条应答上报云端。
 *
 * @param client 云端客户端句柄
 * @param id 云端请求id
 * @param write_prop_params 待写入属性集合
 * @param param 用户参数(未使用)
 */
static void _write_prop(void *client, const char *id, xiot_query_write_prop_params_t *write_prop_params, void *param)
{
    if (!id || !write_prop_params || write_prop_params->prop_cnt <= 0) {
        hal_log_err("write prop: invalid parameter");
        return;
    }

    int prop_cnt = write_prop_params->prop_cnt;
    int local_cnt = 0;
    int mcu_cnt = 0;
    int i;

    xiot_prop_info_t   *local_infos   = calloc(prop_cnt, sizeof(xiot_prop_info_t));
    xiot_prop_result_t *local_results = calloc(prop_cnt, sizeof(xiot_prop_result_t));
    xiot_prop_info_t   *mcu_infos     = calloc(prop_cnt, sizeof(xiot_prop_info_t));
    xiot_prop_val_t    *mcu_vals      = calloc(prop_cnt, sizeof(xiot_prop_val_t));
    if (!local_infos || !local_results || !mcu_infos || !mcu_vals) {
        hal_log_err("write prop: OOM");
        goto out;
    }

    for (i = 0; i < prop_cnt; i++) {
        xiot_prop_info_t *info = write_prop_params->info + i;
        xiot_prop_val_t *val = write_prop_params->vals + i;

        switch (info->siid) {
        case XIOT_SRV_TIMER:
            /* 定时器：模组本地处理 */
            local_infos[local_cnt].did = global_did_get();
            local_infos[local_cnt].siid = info->siid;
            local_infos[local_cnt].piid = info->piid;
            local_results[local_cnt].status = 0;
            local_results[local_cnt].description = "OK";
            local_results[local_cnt].val.type = XIOT_PROPERTY_TYPE_UNKNOWN;
            device_timer_write(id, info->siid, info->piid, val, &local_results[local_cnt]);
            local_cnt++;
            break;

        /* 预留：新增模组本地写入的服务时，在此追加独立 case 分支 */

        default:
            /* 其余属性浅拷贝后统一转发 MCU */
            mcu_infos[mcu_cnt] = *info;
            mcu_vals[mcu_cnt] = *val;
            mcu_cnt++;
            break;
        }
    }

    if (mcu_cnt > 0) {
        xiot_query_write_prop_params_t mcu_params = {
            .prop_cnt = mcu_cnt,
            .info = mcu_infos,
            .vals = mcu_vals,
        };
        xiot_prop_local_result_t local = {
            .cnt = local_cnt,
            .infos = local_infos,
            .results = local_results,
        };
        protocol_prop_write(id, &mcu_params, local_cnt > 0 ? &local : NULL);
    } else if (local_cnt > 0) {
        /* 全部由模组本地处理，直接应答云端 */
        cJSON *write_result = xiot_property_write_result_iq_create(id, local_infos, local_results, local_cnt);
        if (write_result) {
            xcp_client_send(g_client_ctx, write_result);
            cJSON_Delete(write_result);
        }
    }

out:
    /* 仅释放临时数组，属性值由调用方释放，避免重复释放 */
    free(local_infos);
    free(local_results);
    free(mcu_infos);
    free(mcu_vals);
}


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


/**
 * @brief 释放模组本地读取结果中动态申请的属性值
 *
 * @param results 结果数组
 * @param cnt 结果数量
 */
static void _local_result_release(xiot_prop_result_t *results, int cnt)
{
    for (int i = 0; i < cnt; i++) {
        xiot_prop_val_t *val = &results[i].val;
        if (val->type == XIOT_PROPERTY_TYPE_STRING) {
            free(val->s);
            val->s = NULL;
        } else if (val->type == XIOT_PROPERTY_TYPE_COMBINATION) {
            xiot_props_t *props = val->p;
            if (props) {
                free(props->infos);
                free(props->vals);
                free(props);
            }
            val->p = NULL;
        }
    }
}

/**
 * @brief 设备信息属性读取(模组本地处理)
 *
 * @param piid 属性id
 * @param result 输出结果
 */
static void _local_dev_info_prop_read(int piid, xiot_prop_result_t *result)
{
    switch (piid) {
    case XIOT_PROP_FIRM:
        result->val.type = XIOT_PROPERTY_TYPE_STRING;
        result->val.s = strdup(FIRM_VERSION);
        break;
    case XIOT_PROP_OEM:
        result->val.type = XIOT_PROPERTY_TYPE_STRING;
        result->val.s = strdup(OEM_ID);
        break;
    case XIOT_PROP_HW_VERSION:
        result->val.type = XIOT_PROPERTY_TYPE_STRING;
        result->val.s = strdup(HARDWARE_VERSION);
        break;
    default:
        result->status = -1;
        result->description = "Not support this piid";
        result->val.type = XIOT_PROPERTY_TYPE_UNKNOWN;
        break;
    }
}

/**
 * @brief WiFi连接属性读取(模组本地处理)
 *
 * @param piid 属性id
 * @param result 输出结果
 */
static void _local_wifi_conn_prop_read(int piid, xiot_prop_result_t *result)
{
    char buf[32] = {0};

    switch (piid) {
    case XIOT_PIID_IPV4_ADDR:
        wifi_manager_get_ip(buf, sizeof(buf));
        result->val.type = XIOT_PROPERTY_TYPE_STRING;
        result->val.s = strdup(buf);
        break;
    case XIOT_PIID_IPV4_SUBNET_MASK:
        wifi_manager_get_netmask(buf, sizeof(buf));
        result->val.type = XIOT_PROPERTY_TYPE_STRING;
        result->val.s = strdup(buf);
        break;
    case XIOT_PIID_MAC_ADDR:
        wifi_manager_get_mac(buf, sizeof(buf));
        result->val.type = XIOT_PROPERTY_TYPE_STRING;
        result->val.s = strdup(buf);
        break;
    case XIOT_PIID_RSSI:
        result->val.type = XIOT_PROPERTY_TYPE_INT8;
        result->val.i = wifi_manager_get_rssi();
        break;
    default:
        result->status = -1;
        result->description = "Not support this piid";
        result->val.type = XIOT_PROPERTY_TYPE_UNKNOWN;
        break;
    }
}

/**
 * @brief 云端属性读取入口
 *
 * 按 siid 分流：模组本地属性在本函数内直接读取，其余属性打包转发 MCU。
 * 本地读取结果通过 local_result 传入 protocol_prop_read，待 MCU 回复后合并为一条应答上报云端。
 *
 * @param client 云端客户端句柄
 * @param id 云端请求id
 * @param read_prop_params 待读取属性集合
 * @param param 用户参数(未使用)
 */
static void _read_prop(void *client, const char *id, xiot_query_read_prop_params_t *read_prop_params, void *param)
{
    if (!id || !read_prop_params || read_prop_params->prop_cnt <= 0) {
        hal_log_err("read prop: invalid parameter");
        return;
    }

    int prop_cnt = read_prop_params->prop_cnt;
    int local_cnt = 0;
    int mcu_cnt = 0;
    int i;

    xiot_prop_info_t   *local_infos   = calloc(prop_cnt, sizeof(xiot_prop_info_t));
    xiot_prop_result_t *local_results = calloc(prop_cnt, sizeof(xiot_prop_result_t));
    xiot_prop_info_t   *mcu_infos     = calloc(prop_cnt, sizeof(xiot_prop_info_t));
    if (!local_infos || !local_results || !mcu_infos) {
        hal_log_err("read prop: OOM");
        goto out;
    }

    for (i = 0; i < prop_cnt; i++) {
        xiot_prop_info_t *info = read_prop_params->info + i;

        switch (info->siid) {
        case XIOT_SRV_DEV_INFO:
        case XIOT_SRV_WIFI_CONNECTIVITY:
        case XIOT_SRV_TIMER:
            /* 模组本地处理 */
            local_infos[local_cnt].did = global_did_get();
            local_infos[local_cnt].siid = info->siid;
            local_infos[local_cnt].piid = info->piid;
            local_results[local_cnt].status = 0;
            local_results[local_cnt].description = "OK";
            local_results[local_cnt].val.type = XIOT_PROPERTY_TYPE_UNKNOWN;
            if (info->siid == XIOT_SRV_DEV_INFO) {
                _local_dev_info_prop_read(info->piid, &local_results[local_cnt]);
            } else if (info->siid == XIOT_SRV_WIFI_CONNECTIVITY) {
                _local_wifi_conn_prop_read(info->piid, &local_results[local_cnt]);
            } else {
                timer_prop_read(id, info->siid, info->piid, &local_results[local_cnt]);
            }
            local_cnt++;
            break;

        /* 预留：新增模组本地读取的服务时，在此追加独立 case 分支 */

        default:
            /* 其余属性浅拷贝后统一转发 MCU */
            mcu_infos[mcu_cnt] = *info;
            mcu_cnt++;
            break;
        }
    }

    if (mcu_cnt > 0) {
        xiot_query_read_prop_params_t mcu_params = {
            .prop_cnt = mcu_cnt,
            .info = mcu_infos,
        };
        xiot_prop_local_result_t local = {
            .cnt = local_cnt,
            .infos = local_infos,
            .results = local_results,
        };
        /* 本地结果的属性值浅拷贝进协议层，由协议层统一释放 */
        protocol_prop_read(id, &mcu_params, local_cnt > 0 ? &local : NULL);
    } else if (local_cnt > 0) {
        /* 全部由模组本地读取，直接应答云端 */
        cJSON *read_result = xiot_property_read_result_iq_create(id, local_infos, local_results, local_cnt);
        if (read_result) {
            xcp_client_send(g_client_ctx, read_result);
            cJSON_Delete(read_result);
        }
        _local_result_release(local_results, local_cnt);
    }

out:
    free(local_infos);
    free(local_results);
    free(mcu_infos);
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

                if (g_ota_firm_ver) {
                    free(g_ota_firm_ver);
                }
                g_ota_firm_ver = strdup(ota_param.version);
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

                        if (file_download_thread(param->url, param->fireware_path, param->fireware_size, param->md5, xmodem_fireware_download_cb, param) != 0) {
                            result[i].status = -1;
                            result[i].description = "MCU firmware download failed";
                            free(param);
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
            if (mbedtls_md5((const unsigned char *)msg->get_key.access_key, strlen(msg->get_key.access_key), output) != 0) {
                hal_log_err("md5 compute failed");

                return;
            }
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
    case XIOT_MSG_TYPE_MESSAGE_STATUS_CHANGED:
        // 云端初始化成功，同步本地全部属性
        device_info_notify(get_xcp_client_ctx());
        device_timer_notify(get_xcp_client_ctx());
        device_wifi_info_notify(get_xcp_client_ctx());

        reset_req_notify_all_timeout(10);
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

    if (!_g_cloud_buffer) {
        ret = HAL_ERR_NOT_INIT;
        goto iot_cloud_connect_end;
    }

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
        _g_cloud_buffer = NULL;
    }
    return HAL_OK;
}