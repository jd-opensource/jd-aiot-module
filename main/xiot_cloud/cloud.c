#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stddef.h>
#include <esp_heap_caps.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "wav_decoder.h"
#include "freertos/queue.h"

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


typedef enum {
    IOT_CLOUD_STATUS_INIT,
    IOT_CLOUD_STATUS_CHECK,
    IOT_CLOUD_STATUS_START_REQUEST_CONFIG,
    IOT_CLOUD_STATUS_REQUEST_CONFIG_END,
    IOT_CLOUD_STATUS_START_CONNECT,
    IOT_CLOUD_STATUS_CONNECTING,
    IOT_CLOUD_STATUS_CONNECTED,
    IOT_CLOUD_STATUS_CONNECT_FAILED,
    IOT_CLOUD_STATUS_CONNECT_DISCONNED,
    IOT_CLOUD_STATUS_UNKNOW,
}iot_cloud_statue_t;

typedef struct {
    int running;
    void *client_ctx;
    iot_cloud_statue_t state;
    char *token;

    TaskHandle_t task;
    StaticTask_t *tcb;
    StackType_t *stack;
}iot_cloud_t;

iot_cloud_t * _global_iot_cloud = NULL;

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
//#include "protocol.h"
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
            char did[32] = {0x00};
            get_info_by_key(JOYINSIDE_KV_DEV_DID, did, sizeof(did));
            xiot_prop_val_t *v_firminfo = find_action_piid(action, AC_PIID_FIRM_INFO, XIOT_PROPERTY_TYPE_COMBINATION);
            xiot_prop_val_t *v_did = find_action_piid(action, AC_PIID_OTA_DID, XIOT_PROPERTY_TYPE_STRING);
            if (!v_firminfo || !v_did) {
                result->status = -1;
                result->description = "firm info or did is empty";
            } else if (strcmp(v_did->s, did)) {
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
    int ret = 0;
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
            set_info_by_key(JOYINSIDE_KV_DEVICETOKEN, device_token, sizeof(device_token));
            //joyinside_set_event(JOYINSIDE_EVENT_DEVICE_TOKEN_SUCCEED);
        }
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_SET_ACCESS_KEY:
        break;
    case XIOT_MSG_TYPE_MESSAGE_DEV_BIND:
    {
        char did[32] = {0x00};
        int ret = get_info_by_key(JOYINSIDE_KV_DEV_DID, did, sizeof(did));
        if ( ret != JOYINSIDE_OK || !strcmp(msg->dev_bind_unbind.did, did)) {
            // int ret = set_bind_user(msg->dev_bind_unbind.ownerId);
            // if (ret == 0) {
            //     joyinside_log_info("dev bind: user_id(%s)", msg->dev_bind_unbind.ownerId);
            // } else {
            //     joyinside_log_info("dev bind failed");
            // }
        }
    }
        break;
    case XIOT_MSG_TYPE_MESSAGE_DEV_UNBIND:
    {
        char did[32] = {0x00};
        int ret = get_info_by_key(JOYINSIDE_KV_DEV_DID, did, sizeof(did));
        if (ret != JOYINSIDE_OK || !strcmp(msg->dev_bind_unbind.did, did)) {
            joyinside_log_info("device unbind!");
            joyinside_set_event(JOYINSIDE_EVENT_RESET);
        }
    }break;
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

static void xcp_connect_cb(void *param, int is_connect)
{
    joyinside_log_info("xcp connect(%d)\n", is_connect);
    if (is_connect) {
        _global_iot_cloud->state = IOT_CLOUD_STATUS_CONNECT_DISCONNED;

        char devicetoken[33] = {0x00};
        if (get_info_by_key(JOYINSIDE_KV_DEVICETOKEN, devicetoken, sizeof(devicetoken)) != JOYINSIDE_OK) {
            char id[21];
            xcp_client_get_packet_id(_global_iot_cloud->client_ctx, id);
            cJSON *get_access_key = xiot_get_access_key_query_iq_create(id);
            xcp_client_send(_global_iot_cloud->client_ctx, get_access_key);
            cJSON_Delete(get_access_key);
        }
    } else {
        _global_iot_cloud->state = IOT_CLOUD_STATUS_CONNECT_DISCONNED;
    }
}

static void cloud_disconnect()
{
    if (_global_iot_cloud->client_ctx) {
        xcp_client_stop(_global_iot_cloud->client_ctx);
        xcp_client_delete(_global_iot_cloud->client_ctx);
        _global_iot_cloud->state = IOT_CLOUD_STATUS_CONNECT_DISCONNED;
        _global_iot_cloud->client_ctx = NULL;
    }    
}

static void cloud_info_check()
{
    //iot_cloud_statue_t status = IOT_CLOUD_STATUS_UNKNOW;
#define STRING_MAX 1024
    char *tmp = (char *)heap_caps_malloc(STRING_MAX, MALLOC_CAP_SPIRAM);
    if (!tmp) {
        joyinside_log_err("OOM at alloc tmp buffer in cloud info check.");
        goto cloud_info_check_end;
    }
    #if 0
    //pid
    if (get_info_by_key(JOYINSIDE_KV_DEV_PID, tmp, STRING_MAX) != JOYINSIDE_OK) {
        joyinside_log_warn("Not find the pid, in iot cloud check.");
        joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK);
        goto cloud_info_check_end;
    }

    //did
    if (get_info_by_key(JOYINSIDE_KV_DEV_DID, tmp, STRING_MAX) != JOYINSIDE_OK) {
        joyinside_log_warn("Not find the did, in iot cloud check.");
        joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK);
        goto cloud_info_check_end;
    }
    #endif
    //config url
    if (get_info_by_key(JOYINSIDE_KV_CONFIG_REQUEST_URL, tmp, STRING_MAX) != JOYINSIDE_OK) {
        joyinside_log_warn("Not find the public config url. Need bind the device.");
        _global_iot_cloud->state = IOT_CLOUD_STATUS_INIT;
        goto cloud_info_check_end;
    }

    //access url
    int check_flag = 1;
    if (get_info_by_key(JOYINSIDE_KV_ACCESS_POINT_URL, tmp, STRING_MAX) != JOYINSIDE_OK) {
        check_flag = 0;
        joyinside_log_warn("Not find the access point url. Need request the public config");
    }
    
    //dev_cert
    if (check_flag && get_info_by_key(JOYINSIDE_KV_DEV_CERT, tmp, STRING_MAX) != JOYINSIDE_OK ) {
        joyinside_log_warn("Not find the dev cert point url. Need request the public config");
        check_flag = 0;
    }

    //dev_privatekey
    if (check_flag && get_info_by_key(JOYINSIDE_KV_DEV_PRIVATE_KEY, tmp, STRING_MAX) != JOYINSIDE_OK ) {
        joyinside_log_warn("Not find the dev cert point url. Need request the public config");
        check_flag = 0;
    }

    if (check_flag == 0) {
        _global_iot_cloud->state = IOT_CLOUD_STATUS_START_REQUEST_CONFIG;
    } else {
        _global_iot_cloud->state = IOT_CLOUD_STATUS_START_CONNECT;
    }
    
cloud_info_check_end:

    if (tmp) {
        free(tmp);
    }
    return;
}

#define DEV_CERT_MAX 1024
#define DEV_PRIVATE_KEY_MAX 512
#define URL_MAX_LEN 1024

static void iot_cloud_connect()
{
    cloud_disconnect();

    char *tmp = (char *)heap_caps_malloc(DEV_CERT_MAX + DEV_PRIVATE_KEY_MAX + URL_MAX_LEN, MALLOC_CAP_SPIRAM);
    if (!tmp) {
        joyinside_log_err("OOM at alloc iot cloud connect buffer.");
        return;
    }
    memset(tmp, 0x00, DEV_CERT_MAX + DEV_PRIVATE_KEY_MAX + URL_MAX_LEN);

    char did[32] = {0x00};
    char *cert = tmp;
    char *private_key = cert + DEV_CERT_MAX;
    char *access_url = private_key + DEV_PRIVATE_KEY_MAX;

    int ret = JOYINSIDE_OK;
    if (get_info_by_key(JOYINSIDE_KV_DEV_CERT, cert, DEV_CERT_MAX) != JOYINSIDE_OK) {
        joyinside_log_warn("Can't get the cert in flash.");
        _global_iot_cloud->state = IOT_CLOUD_STATUS_CHECK;
        goto iot_cloud_connect_end;
    }

    if (get_info_by_key(JOYINSIDE_KV_DEV_PRIVATE_KEY, private_key, DEV_PRIVATE_KEY_MAX) != JOYINSIDE_OK) {
        joyinside_log_warn("Can't find the private key in flash");
        _global_iot_cloud->state = IOT_CLOUD_STATUS_CHECK;
        goto iot_cloud_connect_end;
    }

    if (get_info_by_key(JOYINSIDE_KV_ACCESS_POINT_URL, access_url, URL_MAX_LEN) != JOYINSIDE_OK) {
        joyinside_log_warn("Can't find the private key in flash");
        _global_iot_cloud->state = IOT_CLOUD_STATUS_CHECK;
        goto iot_cloud_connect_end;
    }

    _global_iot_cloud->client_ctx = xcp_client_new(did, DEV_TYPE, cert, private_key);
    if (!_global_iot_cloud->client_ctx) {
        //reconnect
        _global_iot_cloud->state = IOT_CLOUD_STATUS_CONNECT_FAILED;
    }

    xcp_client_set_url(_global_iot_cloud->client_ctx, access_url, 0);
    xcp_client_register_notify(_global_iot_cloud->client_ctx, xcp_msg, xcp_connect_cb, NULL);
    xcp_client_start(_global_iot_cloud->client_ctx);

    _global_iot_cloud->state = IOT_CLOUD_STATUS_CONNECTING;
iot_cloud_connect_end:

    if (tmp) {
        heap_caps_free(tmp);
    }

    return;    
}

extern int request_public_config(char *url, char *token);
static void request_config()
{
    char *url = (char *)heap_caps_malloc(URL_MAX_LEN, MALLOC_CAP_SPIRAM);
    if ( !url ) {
        joyinside_log_err("OOM at alloc(%d) url buffer int request config.", URL_MAX_LEN);
        _global_iot_cloud->state = IOT_CLOUD_STATUS_CHECK;
        goto request_config_end;
    }

    if (get_info_by_key(JOYINSIDE_KV_CONFIG_REQUEST_URL, url, URL_MAX_LEN) != JOYINSIDE_OK) {
        joyinside_log_err("Get config request url error.");
        _global_iot_cloud->state = IOT_CLOUD_STATUS_CHECK;
        goto request_config_end;
    } 

    if (request_public_config(url, _global_iot_cloud->token) != JOYINSIDE_OK ) {
        joyinside_log_err("Request public config error.");
        _global_iot_cloud->state = IOT_CLOUD_STATUS_CHECK;
         goto request_config_end;
    }

    if (_global_iot_cloud->token) {
        free(_global_iot_cloud->token);
        _global_iot_cloud->token = NULL;
    }

    _global_iot_cloud->state = IOT_CLOUD_STATUS_START_CONNECT;

request_config_end:
    if(url) {
        free(url);
    }
    return;
}

static void iot_cloud_task(void *)
{
    while(_global_iot_cloud->running) {
        switch(_global_iot_cloud->state) {
        case IOT_CLOUD_STATUS_INIT:
            break;
        case IOT_CLOUD_STATUS_CHECK:
            cloud_info_check();
            break;
        case IOT_CLOUD_STATUS_START_CONNECT:
            iot_cloud_connect();
            break;
        case IOT_CLOUD_STATUS_START_REQUEST_CONFIG:
            request_config();
            break;
        case IOT_CLOUD_STATUS_REQUEST_CONFIG_END:
            break;
        case IOT_CLOUD_STATUS_CONNECTING:
            break;
        case IOT_CLOUD_STATUS_CONNECTED:
            //Cloud Connect success 
            break;
        case IOT_CLOUD_STATUS_CONNECT_FAILED:
            break;
        default:
            //vTaskDelay(500/portTICK_PERIOD_MS);
        }
        vTaskDelay(500/portTICK_PERIOD_MS);
    }

    cloud_disconnect();
    

    if (!_global_iot_cloud->tcb) {
        free(_global_iot_cloud->tcb); _global_iot_cloud->tcb = NULL;
    }
    if (!_global_iot_cloud->stack) {
        heap_caps_free(_global_iot_cloud->stack); _global_iot_cloud->stack = NULL;
    }

    if (_global_iot_cloud) {
        free(_global_iot_cloud);
        _global_iot_cloud = NULL;
    }

    vTaskDelete(NULL);
    return;
}

int joyinside_iot_cloud_start()
{
    if (! _global_iot_cloud ) {
        return JOYINSIDE_ERR_NOT_INIT;
    }
    if (_global_iot_cloud->state != IOT_CLOUD_STATUS_START_CONNECT ||
        _global_iot_cloud->state != IOT_CLOUD_STATUS_CONNECT_FAILED ||
        _global_iot_cloud->state != IOT_CLOUD_STATUS_CONNECTED) {
        _global_iot_cloud->state = IOT_CLOUD_STATUS_CHECK;
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_BUSY;
}

int joyinside_iot_cloud_set_token(char *token) 
{
    if (!_global_iot_cloud ) {
        return JOYINSIDE_ERR_NOT_INIT;
    }
    if (_global_iot_cloud->token) {
        free(_global_iot_cloud->token);
    }
    _global_iot_cloud->token = strdup(token);
    return JOYINSIDE_OK;
}

void joyinside_iot_cloud_disconnect()
{
    cloud_disconnect();
}

int joyinside_iot_cloud_init()
{
    if (_global_iot_cloud) {
        joyinside_log_warn("The iot cloud handler will init.");
        return JOYINSIDE_ERR_BUSY;
    } 

    _global_iot_cloud = (iot_cloud_t *)malloc(sizeof(iot_cloud_t));
    if (!_global_iot_cloud) {
        joyinside_log_err("OOM at alloc the global iot cloud handler");
        return JOYINSIDE_ERR_NO_MEM;
    }

    _global_iot_cloud->token = NULL;
    _global_iot_cloud->state = IOT_CLOUD_STATUS_INIT;

#define IOT_CLOUD_TASK_STACK (8*1024)
    _global_iot_cloud->stack = (StackType_t *)heap_caps_malloc(
                                    IOT_CLOUD_TASK_STACK * sizeof(StackType_t) + sizeof(StaticTask_t),
                                    MALLOC_CAP_SPIRAM);
    if (!_global_iot_cloud->stack) {
        joyinside_log_err("OOM at alloc iot cloud stack.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    //StaticTask_t *tcb = (StaticTask_t *)((uint8_t *)stack + (AI_SEND_TASK_STACK * sizeof(StackType_t)));

    _global_iot_cloud->tcb = (StaticTask_t *)malloc(sizeof(StaticTask_t));
    if (!_global_iot_cloud->tcb) {
        heap_caps_free(_global_iot_cloud->stack); _global_iot_cloud->stack = NULL;
        joyinside_log_err("OOM at alloc joyinside send tcp.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    _global_iot_cloud->task =
        xTaskCreateStatic(iot_cloud_task, "iot_cloud", IOT_CLOUD_TASK_STACK, 
                        NULL, 8, _global_iot_cloud->stack, _global_iot_cloud->tcb);
    if (!_global_iot_cloud->task) {
        joyinside_log_err("Create iot cloud task failed.");
        heap_caps_free(_global_iot_cloud->stack); _global_iot_cloud->stack = NULL;
        free(_global_iot_cloud->tcb); _global_iot_cloud->tcb = NULL;
        return JOYINSIDE_ERR_FAIL;
    }

    return JOYINSIDE_ERR_OK;
}

void joyinside_iot_cloud_deinit()
{
    cloud_disconnect();
    _global_iot_cloud->running = 0;
    _global_iot_cloud->state = IOT_CLOUD_STATUS_UNKNOW;
    return;
}

void *get_xcp_client_ctx()
{
    return _global_iot_cloud->client_ctx;
}