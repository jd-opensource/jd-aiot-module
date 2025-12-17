#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stddef.h>

#include "joyinside_kv.h"
#include "joyinside_log.h"
#include "mbedtls/md5.h"
#include "timestamp_calc.h"
#include "object_model.h"
#include "ota_message.h"
#include "dev_info.h"
#include "ota.h"
#include "joyinside_event.h"
#include "state.h"

#include "cloud.h"


static void *g_client_ctx = NULL;

void *get_xcp_client_ctx(void)
{
    return g_client_ctx;
}

static void wifi_conn_prop_read(const char *id, int siid, int piid, xiot_prop_result_t *result)
{
    switch (piid) {
    case AC_PIID_IPV4_ADDR:
        char addr[32];
        // wifi_manager_get_ip(addr, sizeof(addr));
        // result->val.s = strdup(addr);
        // result->val.type = XIOT_PROPERTY_TYPE_STRING;
        break;
    case AC_PIID_IPV4_SUBNET_MASK:
        char submask[32];
        // wifi_manager_get_netmask(submask, sizeof(submask));
        // result->val.s = strdup(submask);
        // result->val.type = XIOT_PROPERTY_TYPE_STRING;
        break;
    case AC_PIID_MAC_ADDR:
        char mac[32];
        // wifi_manager_get_mac(mac, sizeof(mac));
        // result->val.s = strdup(mac);
        // result->val.type = XIOT_PROPERTY_TYPE_STRING;
        break;
    case AC_PIID_RSSI:
        // result->val.i = wifi_manager_get_rssi();
        // result->val.type = XIOT_PROPERTY_TYPE_INI8;
        break;
    default:
        break;
    }
}

static xiot_prop_val_t *find_action_piid(xiot_action_t *action, int piid, int type)
{
    for (int i = 0; i < action->arg_cnt; i ++) {
        xiot_prop_arg_t *arg = action->args + i;
        if (arg->info.piid == piid) {
            if (arg->val_cnt <= 0) {
                joyinside_log_err("(%d.%d.%d) arg->val_cnt=%d, exit", i, piid, type, arg->val_cnt);
                return NULL;
            }
            xiot_prop_val_t *val = arg->vals;
            if (val->type != type) {
                joyinside_log_err("(%d.%d.%d) arg->val_type=%d, not type(%d)", i, piid, type, val->type, type);
                return NULL;
            }
            return arg->vals;
        }
    }
    return NULL;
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
#include "protocol.h"
void device_uart_write(int ssid, int piid,  xiot_prop_info_t *val, xiot_prop_result_t *result)
{
    // serialport_property *props = calloc(write_prop_params->prop_cnt, sizeof(serialport_property));

}

static void _write_prop_test(void *client, const char *id, xiot_query_write_prop_params_t *write_prop_params)
{
    for (int i = 0; i < write_prop_params->prop_cnt; i++) {

    }
}

static void _write_prop(void *client, const char *id, xiot_query_write_prop_params_t *write_prop_params)
{
    xiot_prop_result_t *result = calloc(write_prop_params->prop_cnt, sizeof(xiot_prop_result_t));
    for (int i = 0; i < write_prop_params->prop_cnt; i++) {
        result[i].status = 0;
        result[i].description = "OK";
        xiot_prop_info_t *info = write_prop_params->info + i;
        xiot_prop_val_t *val = write_prop_params->vals + i;
        // if (info->siid == AC_SRV_CONTROL) {
        //     device_contorl_write(id, info->piid, val, result + i);
        // } else if (info->siid == AC_SRV_TIMER) {
        //     device_timer_write(id, info->siid, info->piid, val, result + i);
        // }


    }

    cJSON *write_result = xiot_property_write_result_iq_create(id, write_prop_params->info, result, write_prop_params->prop_cnt);
    xcp_client_send(client, write_result);
    free(result);
    cJSON_Delete(write_result);
}

static void _read_prop(void *client, const char *id, xiot_query_read_prop_params_t *read_prop_params)
{
    xiot_prop_result_t *result = calloc(read_prop_params->prop_cnt, sizeof(xiot_prop_result_t));
    joyinside_log_info("%d", read_prop_params->prop_cnt);
    for(int i = 0; i < read_prop_params->prop_cnt; i++) {
        xiot_prop_info_t *info = read_prop_params->info + i;
        int siid = info->siid;
        int piid = info->piid;

        // if (siid == AC_SRV_WIFI_CONNECTIVITY) {
        //     wifi_conn_prop_read(id, siid, piid, result + i);
        // }
        
    }
    cJSON *read_result = xiot_property_read_result_iq_create(id, read_prop_params->info, result, read_prop_params->prop_cnt);
    xcp_client_send(client, read_result);
    read_result_release(result, read_prop_params->prop_cnt);
    free(result);
    cJSON_Delete(read_result);
}

static void _action_out(void *client, const char *id, xiot_query_action_params_t *action_in)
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
                result->status = -1;
                result->description = "firm info or did is empty";
            } else if (strcmp(v_did->s, global_did_get())) {
                result->status = -1;
                result->description = "did not match";
            } else {
                char md5[32] = {0};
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

static void _get_children(void *client, const char *id)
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

static void xcp_msg(void *param, xiot_cloud_msg_t *msg)
{
    joyinside_log_info("[%s:%d] xcp_msg(%d)", __func__, __LINE__, msg->type);
    switch (msg->type) {
    case XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP:
        _write_prop(param, msg->id, &msg->write_prop);
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_READ_PROP:
        _read_prop(param, msg->id, &msg->read_prop);
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS:
        _action_out(param, msg->id, &msg->action_invoke);
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_READ_CHILDS:
        _get_children(param, msg->id);
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY:
        if (msg->get_key.access_key != NULL) {
            joyinside_log_info("accessKey: %s", msg->get_key.access_key);
            uint8_t output[16];
            char device_token[33];
            mbedtls_md5((const unsigned char *)msg->get_key.access_key, strlen(msg->get_key.access_key), output);
            for (int i = 0; i < 16; i++) {
                sprintf(&device_token[i * 2], "%02x", output[i]);
            }
            device_token[32] = '\0';
            joyinside_log_info("device Token: %s", device_token);
            global_device_token_set(device_token);
            joyinside_set_event(JOYINSIDE_EVENT_DEVICE_TOKEN_SUCCEED);
        }
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_SET_ACCESS_KEY:
        break;
    case XIOT_MSG_TYPE_MESSAGE_DEV_BIND:
        if (!strcmp(msg->dev_bind_unbind.did, global_did_get())) {
            // int ret = set_bind_user(msg->dev_bind_unbind.ownerId);
            // if (ret == 0) {
            //     joyinside_log_info("dev bind: user_id(%s)", msg->dev_bind_unbind.ownerId);
            // } else {
            //     joyinside_log_info("dev bind failed");
            // }
        }
        break;
    case XIOT_MSG_TYPE_MESSAGE_DEV_UNBIND:
        if (!strcmp(msg->dev_bind_unbind.did, global_did_get())) {
            joyinside_log_info("device unbind!");
            // char user_id[256];
            // int ret = get_bind_user(user_id);
            // if (ret != 0) {
            //     joyinside_log_warn("dev not bind! ingnore");
            // } else if (strcmp(msg->dev_bind_unbind.ownerId, user_id)) {
            //     joyinside_log_warn("unbind user_id not match, ingnore");
            // } else {
            //     // system_factory();
            //     //恢复出厂设置
            // }
        }
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_GET_TIMESTAMP:
        if (msg->get_timestamp.receive != NULL && msg->get_timestamp.transmit != NULL) {
            uint64_t receive_time = strtoull(msg->get_timestamp.receive, NULL, 10);
            uint64_t transmit_time = strtoull(msg->get_timestamp.transmit, NULL, 10);
            timestamp_calc(receive_time, transmit_time);
        }
        break;
    case XIOT_MSG_TYPE_IQ_ERROR:
        break;
    default:
        break;
    }
}


void *cloud_start(xcp_connect_evt_cb_t connect_cb, const char *url, const char *did, const char *dev_crt, const char *dev_key)
{
    if (dev_crt == NULL || dev_key == NULL) {
        return NULL;
    }

    void *client_ctx = xcp_client_new(did, DEV_TYPE, dev_crt, dev_key);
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