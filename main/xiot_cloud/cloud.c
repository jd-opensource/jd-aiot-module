#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stddef.h>
#include <esp_heap_caps.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "joyinside_kv.h"
#include "joyinside_log.h"
#include "mbedtls/md5.h"
#include "timestamp_calc.h"
#include "object_model.h"
#include "ota_message.h"
#include "dev_info.h"
#include "ota.h"
#include "cias_ota.h"   // us673_ota_is_running: US673 UART 异步升级阶段判定
#include "joyinside_event.h"
#include "state.h"
#include "protocol.h"
#include "spec_protocol.h"
#include "joyinside_timer.h"
#include "uart_handler.h"
#include "resource_download.h"
#include "xmodem_ota.h"
#include "device_timer.h"

#include "cloud.h"

#define DEV_CERT_MAX 1024
#define DEV_PRIVATE_KEY_MAX 512
#define URL_MAX_LEN 256

#define BUFFER_MAX  (DEV_CERT_MAX+DEV_PRIVATE_KEY_MAX+URL_MAX_LEN)

static void * _global_iot_ctx = NULL;
static char *_cloud_buffer = NULL;

/* MCU firmware OTA download-phase guard: set before spawning the worker and
   cleared when the worker finishes (successful handoff or failure). Together
   with xmodem_ota_is_running() it rejects a duplicate MCU OTA action. */
static volatile bool s_mcu_ota_running;

static int32_t __prop_notify_all_time = 0;
static bool __prop_noify_self = false;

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
    //joyinside_log_debug(">>>>> next prop notify all time sec: %d", __prop_notify_all_time);
    if (__prop_notify_all_time > 0) {
        __prop_notify_all_time -= sec;
    }
    if ( joyinside_iot_cloud_is_connected() && __prop_notify_all_time <= 0) {

        if (__prop_noify_self) {
            module_propites_notify(get_xcp_client_ctx());
            __prop_noify_self = false;
        }

        #ifndef CONFIG_VENDOR_DEMO
        protocol_req_notify_all();
        __prop_notify_all_time = 60; //1m retry
        #else
        __prop_notify_all_time = 60*60*3; //3 hour retry
        #endif
    }
}

void reset_req_notify_all_timeout(int32_t timeout_sec, bool self_nofiy)
{
    __prop_notify_all_time = timeout_sec;
    __prop_noify_self = self_nofiy;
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

void timer_prop_read(const char *id, int siid, int piid, xiot_prop_result_t *result)
{
    timer_prop_t *timer_prop = device_get_timer(piid);
    if (!timer_prop) {
        goto failed;
    }
    if (timer_prop->is_countdown) {
        xiot_props_t *props = (xiot_props_t *)calloc(1, sizeof(xiot_props_t));
        if (!props) {
            joyinside_log_err("malloc props failed\r\n");
            goto failed;
        }
        props->prop_cnt = COUNTDOWN_COMBINATION_NUM;
        props->infos = (xiot_prop_info_t *)calloc(COUNTDOWN_COMBINATION_NUM, sizeof(xiot_prop_info_t));
        if (!props->infos) {
            joyinside_log_err("malloc props->infos fail \r\n");
            free(props);
            goto failed;
        }
        props->vals = (xiot_prop_val_t *)calloc(COUNTDOWN_COMBINATION_NUM, sizeof(xiot_prop_val_t));
        if (!props->vals) {
            joyinside_log_err("malloc props->vals fail \r\n");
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
            joyinside_log_err("malloc props failed\r\n");
            goto failed;
        }
        props->prop_cnt = TIMER_COMBINATION_NUM;
        props->infos = (xiot_prop_info_t *)calloc(TIMER_COMBINATION_NUM, sizeof(xiot_prop_info_t));
        if (!props->infos) {
            joyinside_log_err("malloc props->infos fail \r\n");
            free(props);
            goto failed;
        }
        props->vals = (xiot_prop_val_t *)calloc(TIMER_COMBINATION_NUM, sizeof(xiot_prop_val_t));
        if (!props->vals) {
            joyinside_log_err("malloc props->vals fail \r\n");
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
        if (info->piid == XIOT_PIID_TIME) {
            if (val->type == XIOT_PROPERTY_TYPE_INT32) {
                joyinside_log_info("piid on val-type(%d) not uint32_t: %i", val->type, val->i);
                timestamp_sec = val->i;
            }
        } else if (info->piid == XIOT_PIID_SWITCH) {
            if (val->type == XIOT_PROPERTY_TYPE_BOOL) {
                joyinside_log_info("piid on val-type(%d) not bool: %d", val->type, val->u);
                on_off = val->u;
            }
        } else if (info->piid == XIOT_PIID_VAL) {
            if (val->type == XIOT_PROPERTY_TYPE_BOOL) {
                joyinside_log_info("piid on val-type(%d) not bool: %d", val->type, val->u);
                valid = val->u;
            }
        } else if (info->piid == XIOT_PIID_COUNTDOWN) {
            if (val->type == XIOT_PROPERTY_TYPE_INT32) {
                joyinside_log_info("piid on val-type(%d) not uint32_t: %i", val->type, val->i);
                countdown_sec = val->i;
            }
        }
    }
    joyinside_log_info("timestamp_sec: %d, on_off: %d, valid: %d, countdown_sec: %d", timestamp_sec, on_off, valid, countdown_sec);
    device_set_timer(piid, timestamp_sec, countdown_sec, on_off, valid);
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
    xcp_client_get_packet_id(_global_iot_ctx, xid);
    xiot_prop_info_t info;
    info.siid = siid;
    info.piid = piid;
    info.did = global_get_did();

    cJSON *prop_report = xiot_property_change_message_create(xid, &info, val, 1);
    xcp_client_send(_global_iot_ctx, prop_report);
    cJSON_Delete(prop_report);
}

static void _write_prop(void *client, const char *id, xiot_query_write_prop_params_t *write_prop_params)
{
    protocol_prop_write(id, write_prop_params);
}

static void _read_prop(void *client, const char *id, xiot_query_read_prop_params_t *read_prop_params)
{
    protocol_prop_read(id, read_prop_params);
}
extern int joyinside_cloud_disconnect(int wait, int notify);

/* MCU firmware OTA worker: download + CRC run on a dedicated task so the
   invoke-actions reply is not held up (the cloud requires a reply within 3s).
   Failures are reported via the OTA state event, not the action reply. */
static void mcu_ota_worker(void *arg)
{
    xiot_ota_param_t *param = (xiot_ota_param_t *)arg;

    /* Delete the previous image before fetching the new one. */
    xiot_ota_param_t *last = heap_caps_calloc(1, sizeof(*last), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (last) {
        get_info_by_key(JOYINSIDE_KV_MCU_OTA_PARAMS, (char *)last, sizeof(*last));
        if (last->fireware_path[0] != '\0') {
            spiffs_delete_if_exist(last->fireware_path);
        }
        heap_caps_free(last);
    }

    if (file_download(param->url, param->fireware_path, param->fireware_size, param->md5, NULL) != 0) {
        joyinside_log_err("MCU firmware download failed");
        cloud_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_DOWNLOAD_FAILED, 0);
    } else if (joyinside_calculate_file_crc32(param->fireware_path, param->fireware_size, &param->crc32) != 0) {
        joyinside_log_err("MCU firmware crc32 failed");
        cloud_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_VERFICATION_FAILED, 0);
    } else {
        /* Persist only after a good download+crc, so READ_OTA_START never serves a bad image. */
        if (set_info_by_key(JOYINSIDE_KV_MCU_OTA_PARAMS, (char *)param, sizeof(*param)) != JOYINSIDE_OK) {
            joyinside_log_err("MCU OTA: persist params failed");
        }
        joyinside_log_info("MCU OTA: version=%s md5=%s crc32=0x%x", param->version, param->md5, param->crc32);
        if (xmodem_ota_start_at_protocol(param) != JOYINSIDE_ERR_OK) {
            /* Enqueue failed: ownership stays here, release it. */
            joyinside_log_err("MCU OTA: start_at_protocol failed");
            cloud_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_UPDATE_FAILED, 0);
            s_mcu_ota_running = false;
            free(param);
            vTaskDelete(NULL);
            return;
        }
        /* Ownership transferred to the protocol ack callback; the XMODEM
           transfer (xmodem_ota_is_running) now guards re-entry. */
        s_mcu_ota_running = false;
        vTaskDelete(NULL);
        return;
    }
    s_mcu_ota_running = false;
    free(param);
    vTaskDelete(NULL);
}

static void _action_out(void *client, const char *id, xiot_query_action_params_t *action_in)
{
    int i = 0;
#ifndef PROCESS_MUTE_ACTIONS
    if (action_in->action_cnt != 1) {
        joyinside_log_err("The system can't process more actions.");
        xiot_action_result_t *result = calloc(action_in->action_cnt, sizeof(xiot_action_result_t));
        for (i = 0; i < action_in->action_cnt; i ++) {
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
    int piid = action->info.aiid;
    const char *did = action->info.did;
    if (siid == AC_SRV_OTA) {
        xiot_prop_val_t *v_firminfo = find_action_piid(action, AC_PIID_FIRM_INFO, XIOT_PROPERTY_TYPE_COMBINATION);
        xiot_prop_val_t *v_did = find_action_piid(action, AC_PIID_OTA_DID, XIOT_PROPERTY_TYPE_STRING);
        // xiot_prop_val_t *type = find_action_piid(v_firminfo->p, AC_PIID_FIRMWARE_TYPE, XIOT_PROPERTY_TYPE_STRING);
        if (!v_firminfo || !v_did) {
            result[i].status = -1;
            
        } else if (strcmp(v_did->s, global_get_did())) {
            result[i].status = -1;
            result[i].description = "did not match";
        } else {
            xiot_ota_param_t ota_param = {0};
            int ret = xiot_check_ota_message(v_firminfo->p, &ota_param);
            if (ret == 0) {
                result[i].status = 0;
                result[i].description = "OK";

                if (strcasecmp(ota_param.type, AC_PIID_FIRMWARE_TYPE_MODEL_STRING) == 0) {
                    // 防重入: 组合固件 OTA 分 ESP32 下载(ota_is_running) + US673 UART 异步升级(us673_ota_is_running)两阶段, 任一阶段在进行就拒绝新 OTA。
                    if (ota_is_running() || us673_ota_is_running()) {
                        joyinside_log_warn("OTA already in progress, reject duplicate OTA action");
                        result[i].status = -1;
                        result[i].description = "ota busy";
                    } else {
                        ota_start(ota_param.url, cloud_ota_state_report, ota_param.md5, NULL);
                    }
                } else {
                    /* MCU firmware: reply OK immediately (cloud requires a reply
                       within 3s), then download + CRC + hand to the XMODEM bridge
                       on a dedicated worker task. Failures surface via the OTA
                       state event, not the action reply. */
                    if (ota_is_running() || us673_ota_is_running() || xmodem_ota_is_running() || s_mcu_ota_running) {
                        joyinside_log_warn("OTA already in progress, reject MCU OTA action");
                        result[i].status = -1;
                        result[i].description = "ota busy";
                    } else {
                        result[i].status = 0;
                        result[i].description = "OK";
                        xiot_ota_param_t *param = calloc(1, sizeof(xiot_ota_param_t));
                        if (param) {
                            memcpy(param, &ota_param, sizeof(*param));
                            char file_path[XMODEM_OTA_FIREWARE_NAME_MAX_LEN] = {0};
                            snprintf(file_path, sizeof(file_path), "%s/%s.bin", DOWNLOAD_FILE_PATH, ota_param.version);
                            strncpy(param->fireware_path, file_path, sizeof(param->fireware_path) - 1);
                            param->fireware_path[sizeof(param->fireware_path) - 1] = '\0';

                            s_mcu_ota_running = true;
                            TaskHandle_t handle = NULL;
                            if (xTaskCreatePinnedToCoreWithCaps(mcu_ota_worker, "mcu_ota", 6 * 1024, param, 4, &handle, tskNO_AFFINITY, MALLOC_CAP_INTERNAL) != pdPASS) {
                                joyinside_log_err("MCU OTA: worker task create failed");
                                s_mcu_ota_running = false;
                                cloud_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_DOWNLOAD_FAILED, 0);
                                free(param);
                            }
                        } else {
                            joyinside_log_err("MCU OTA: OOM copying params");
                            result[i].status = -1;
                            result[i].description = "OOM";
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
    joyinside_log_debug(">>>>>>>>>>> ota action out");
    cJSON *action_out = xiot_action_result_iq_create(id, result, action_in->action_cnt);
    char *json = cJSON_PrintUnformatted(action_out);
    if (json) {
        joyinside_log_debug("self_action_out: %s", json);
        cJSON_free(json);
    }
    xcp_client_send(client, action_out);
    cJSON_Delete(action_out);

    free(result);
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

static void xcp_msg(void *ctx, xiot_cloud_msg_t *msg, void *param)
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
        }
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_SET_ACCESS_KEY:
        break;
    case XIOT_MSG_TYPE_MESSAGE_DEV_BIND:
    {
        if ( !strcmp(msg->dev_bind_unbind.did, global_get_did())) {
            joyinside_log_info("dev bind: user_id(%s)", msg->dev_bind_unbind.ownerId);
            set_info_by_key(JOYINSDIE_KV_USER_ID, msg->dev_bind_unbind.ownerId, strlen(msg->dev_bind_unbind.ownerId));
        }
    }
        break;
    case XIOT_MSG_TYPE_MESSAGE_DEV_UNBIND:
    {
        if (!strcmp(msg->dev_bind_unbind.did, global_get_did())) {
            joyinside_log_info("device unbind!");
            joyinside_log_warn("XioT cloud has some error, need device drop this message.");
            joyinside_log_warn("This error is muti owerid need first to unbind user by device config.");
            joyinside_log_warn("Hangxinyu promise fix the error on 2026.03.15.");
            joyinside_set_event(JOYINSIDE_EVENT_RESET);
        }
    }break;
    case XIOT_MSG_TYPE_IQ_RESULT_GET_TIMESTAMP:
        if (msg->get_timestamp.receive != NULL && msg->get_timestamp.transmit != NULL) {
            uint64_t receive_time = strtoull(msg->get_timestamp.receive, NULL, 16);
            uint64_t transmit_time = strtoull(msg->get_timestamp.transmit, NULL, 16);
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
        char devicetoken[33] = {0x00};
        if (get_info_by_key(JOYINSIDE_KV_DEVICETOKEN, devicetoken, sizeof(devicetoken)) != JOYINSIDE_OK) {
            char id[21];
            xcp_client_get_packet_id(_global_iot_ctx, id);
            cJSON *get_access_key = xiot_get_access_key_query_iq_create(id);
            xcp_client_send(_global_iot_ctx, get_access_key);
            cJSON_Delete(get_access_key);
        }
        //module_propites_notify(get_xcp_client_ctx());
        reset_req_notify_all_timeout(10, true);
        joyinside_set_event(JOYINSIDE_EVENT_XIOT_CLOUD_CONNECTED);
    } else {
        joyinside_set_event(JOYINSIDE_EVENT_XIOT_CLOUD_DISCONNECT);
    }
}

static void cloud_disconnect()
{
    if (_global_iot_ctx) {
        xcp_client_stop(_global_iot_ctx);
        xcp_client_delete(_global_iot_ctx);
        _global_iot_ctx = NULL;
    }    
}

int joyinside_iot_cloud_start()
{
    cloud_disconnect();
    
    int ret = JOYINSIDE_OK;

    if (!_cloud_buffer) {
        ret = JOYINSIDE_ERR_NOT_INIT;
        goto iot_cloud_connect_end;
    }

    memset(_cloud_buffer, 0x00, BUFFER_MAX);
    char *cert = _cloud_buffer;
    char *psk = _cloud_buffer + DEV_CERT_MAX;
    char *access_url = _cloud_buffer + (DEV_CERT_MAX + DEV_PRIVATE_KEY_MAX);

    if (get_info_by_key(JOYINSIDE_KV_DEV_CERT, cert, DEV_CERT_MAX) != JOYINSIDE_OK) {
        joyinside_log_warn("Can't get the cert in flash.");
        ret = JOYINSIDE_ERR_NOT_INIT;
        goto iot_cloud_connect_end;
    }

    if (get_info_by_key(JOYINSIDE_KV_DEV_PRIVATE_KEY, psk, DEV_PRIVATE_KEY_MAX) != JOYINSIDE_OK) {
        joyinside_log_warn("Can't find the private key in flash");
        ret = JOYINSIDE_ERR_NOT_INIT;
        goto iot_cloud_connect_end;
    }

    if (get_info_by_key(JOYINSIDE_KV_ACCESS_POINT_URL, access_url, URL_MAX_LEN) != JOYINSIDE_OK) {
        joyinside_log_warn("Can't find the private key in flash");
        ret = JOYINSIDE_ERR_NOT_INIT;
        goto iot_cloud_connect_end;
    }

    int pid = 0;
    
    if (get_info_by_key(JOYINSIDE_KV_DEV_PID, (char *)&pid, sizeof(pid)) != JOYINSIDE_OK) {
        joyinside_log_warn("Can't find the pid in flash");
        ret = JOYINSIDE_ERR_NOT_INIT;
        goto iot_cloud_connect_end;
    }

    uint8_t feature_version = 0;
    if (get_info_by_key(JOYINSIDE_KV_DEV_FEATURE_VERSION, (char *)&feature_version, sizeof(feature_version)) != JOYINSIDE_OK) {
        joyinside_log_warn("Can't find the model version in flash, use the default version: 1");
        feature_version = 1;
        //ret = JOYINSIDE_ERR_NOT_INIT;
        //goto iot_cloud_connect_end;
    }

    _global_iot_ctx = xcp_client_new(global_get_did(), (char *)&feature_version, cert, psk);
    if (!_global_iot_ctx) {
        ret = JOYINSIDE_ERR_NOT_INIT;
        goto iot_cloud_connect_end;
    }
    joyinside_log_debug(">>> accessurl: %s", access_url);
    joyinside_log_debug(">>> pid: %d", pid);
    joyinside_log_debug(">>> feature_version: %d", feature_version);

    snprintf(access_url + strlen(access_url), URL_MAX_LEN - strlen(access_url),
            "/%s/%d/%d", global_get_did(),pid, feature_version);
    joyinside_log_info("Connect iot cloud url: %s", access_url);

    xcp_client_set_url(_global_iot_ctx, access_url, 0);
    xcp_client_register_notify(_global_iot_ctx, xcp_msg, xcp_connect_cb, (void *)_global_iot_ctx);
    xcp_client_start(_global_iot_ctx);

    ret = JOYINSIDE_OK;
  
iot_cloud_connect_end:

    return ret; 
}

void joyinside_iot_cloud_disconnect()
{
    cloud_disconnect();
}

int joyinside_iot_cloud_init()
{
    if (_cloud_buffer) {
        joyinside_log_err("iot cloud has init.");
        return JOYINSIDE_ERR_BUSY;
    }
    _cloud_buffer = heap_caps_malloc(DEV_CERT_MAX + DEV_PRIVATE_KEY_MAX + URL_MAX_LEN, MALLOC_CAP_SPIRAM);
    if (!_cloud_buffer) {
        joyinside_log_err("OOM at alloc(%d) in iot cloud init.", DEV_CERT_MAX + DEV_PRIVATE_KEY_MAX + URL_MAX_LEN);
        return JOYINSIDE_ERR_NO_MEM;        
    }
    joyinside_log_debug("iot cloud init start.");
    return JOYINSIDE_ERR_OK;
}

void joyinside_iot_cloud_deinit()
{
    cloud_disconnect();

    if (_cloud_buffer) {
        heap_caps_free(_cloud_buffer);
        _cloud_buffer = NULL;
    }
    return;
}

void *get_xcp_client_ctx()
{
    return _global_iot_ctx;
}

int joyinside_iot_cloud_is_connected()
{
    if (_global_iot_ctx) {
        return xcp_client_is_connected(_global_iot_ctx);
    }
    return 0;    
}