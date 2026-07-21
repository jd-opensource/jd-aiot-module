#include <stdint.h>
#include <string.h>
#include "xcp_client.h"
#include "cloud.h"

#include "dev_info.h"
#include "protocol.h"
#include "joyinside_format.h"
#include "joyinside_common.h"
#include "uart_handler.h"
#include "spec_protocol.h"
#include "hal_log.h"
#include "hal_time.h"

#include "wifi_manager.h"
#include "global.h"

#include "object_model.h"

#include "version.h"

#include "math.h"

#define SPEC_PROTOCOL_RESULT_PROP       0
#define SPEC_PROTOCOL_RESULT_ACTION     1
typedef struct {
    char *id;
    int index;
    xiot_prop_info_t *infos;
    int result_type;
    union {
        xiot_prop_result_t *prop_result;
        xiot_action_result_t *action_result;
    };
} protocol_result_t;

void protocol_result_release(void *user_data) 
{
    if (!user_data) return;
    protocol_result_t *p_result = (protocol_result_t *)user_data;

    if (p_result->id) { 
        free(p_result->id);
        p_result->id = NULL; 
    }
    if (p_result->infos) {
        //free(p_result->infos);
        p_result->infos = NULL;
    }
    if (p_result->result_type == SPEC_PROTOCOL_RESULT_PROP) {
        if (p_result->prop_result) {
            for(int i = 0; i < p_result->index; i++) {
                if (p_result->prop_result[i].val.type == XIOT_PROPERTY_TYPE_STRING) {
                    if (p_result->prop_result[i].val.s) {
                        free(p_result->prop_result[i].val.s);
                        p_result->prop_result[i].val.s = NULL;
                    }
                } 
            }
            //free(p_result->prop_result);
            p_result->prop_result = NULL;
        }
    } else if (p_result->result_type == SPEC_PROTOCOL_RESULT_ACTION) {
        if (p_result->action_result) {
            xiot_action_result_release(p_result->action_result);
            free(p_result->action_result); 
            p_result->action_result = NULL;
        }
    }
    if (p_result) free(p_result);
}

void result_code_parse(int code, xiot_prop_result_t *result)
{
    switch (code) {
    case UART_PROTOCOL_SUCCESS:
        result->status = 0;
        result->description = "OK";
        break;
    case UART_PROTOCOL_WAIT_EXECUTE:
        result->status = 0;
        result->description = "WAIT EXECUTE";
        break;
    case UART_PROTOCOL_ERR_UNDEFINED:
        result->status = -1;
        result->description = "UNDEFINED";
        break;
    case UART_PROTOCOL_ERR_INTERNAL:
        result->status = -1;
        result->description = "INTERNAL";
        break;
    case UART_PROTOCOL_ERR_INVALID_ACCESSKEY:
        result->status = -1;
        result->description = "INVALID ACCESSKEY";
        break;
    case UART_PROTOCOL_ERR_DEVICE_NOT_FOUND:
        result->status = -1;
        result->description = "DEVICE NO FOUND";
        break;
    case UART_PROTOCOL_ERR_UNSUPPORTED_REQ:
        result->status = -1;
        result->description = "UNSUPPORTED REQ";
        break;
    case UART_PROTOCOL_ERR_TIMEOUT:
        result->status = -1;
        result->description = "TIMEOUT";
        break;
    default:
        result->status = -1;
        result->description = "Undefine Error code";
        break;
    }
}

void action_result_code_parse(int code, xiot_action_result_t *result)
{
    switch (code) {
    case UART_PROTOCOL_SUCCESS:
        result->status = 0;
        result->description = "OK";
        break;
    case UART_PROTOCOL_WAIT_EXECUTE:
        result->status = 0;
        result->description = "WAIT EXECUTE";
        break;
    case UART_PROTOCOL_ERR_UNDEFINED:
        result->status = -1;
        result->description = "UNDEFINED";
        break;
    case UART_PROTOCOL_ERR_INTERNAL:
        result->status = -1;
        result->description = "INTERNAL";
        break;
    case UART_PROTOCOL_ERR_INVALID_ACCESSKEY:
        result->status = -1;
        result->description = "INVALID ACCESSKEY";
        break;
    case UART_PROTOCOL_ERR_DEVICE_NOT_FOUND:
        result->status = -1;
        result->description = "DEVICE NO FOUND";
        break;
    case UART_PROTOCOL_ERR_UNSUPPORTED_REQ:
        result->status = -1;
        result->description = "UNSUPPORTED REQ";
        break;
    case UART_PROTOCOL_ERR_TIMEOUT:
        result->status = -1;
        result->description = "TIMEOUT";
        break;
    default:
        result->status = -1;
        result->description = "Undefine Error code";
        break;
    }
}

static int property_value_set(uint8_t type, uint8_t *payload, xiot_prop_val_t *val, uint16_t *used_len)
{
    if (!payload || !val || !used_len) {
        return -1;
    }
    *used_len = 0;

    switch (type) 
    {
    case UART_XIOT_FORMAT_BOOL:
        val->type = XIOT_PROPERTY_TYPE_BOOL;
        val->u = (uint8_t)payload[0];
        *used_len = 1;
        break;
    case UART_XIOT_FORMAT_UINT8:
        val->type = XIOT_PROPERTY_TYPE_UINT8;
        val->u = (uint32_t)payload[0];
        *used_len = 1;
        break;
    case UART_XIOT_FORMAT_UINT16:
        val->type = XIOT_PROPERTY_TYPE_UINT16;
        val->u = (uint32_t)READ_U16_BE(payload);
        *used_len = 2;
        break;
    case UART_XIOT_FORMAT_UINT32:
        val->type = XIOT_PROPERTY_TYPE_UINT32;
        val->u = (uint32_t)READ_U32_BE(payload);
        *used_len = 4;
        break;
    case UART_XIOT_FORMAT_INT8:
        val->type = XIOT_PROPERTY_TYPE_INT8;
        val->i = (int8_t)payload[0];
        *used_len = 1;
        break;
    case UART_XIOT_FORMAT_INT16:
        val->type = XIOT_PROPERTY_TYPE_INT16;
        val->i = (int16_t)READ_I16_BE(payload);
        *used_len = 2;
        break;
    case UART_XIOT_FORMAT_INT32:
        val->type = XIOT_PROPERTY_TYPE_INT32;
        val->i = (int32_t)READ_I32_BE(payload);
        *used_len = 4;
        break;
    case UART_XIOT_FORMAT_STRING:
        val->type = XIOT_PROPERTY_TYPE_STRING;
        uint8_t len = payload[0];
        // val->s = malloc(len + 1);
        val->s = malloc(len + 1);
        memset(val->s, 0, len + 1);
        if (!val->s) return -1;
        memcpy(val->s, payload + 1, len);
        val->s[len] = '\0';
        *used_len = 1 + len;
        break;
    case UART_XIOT_FORMAT_FLOAT:
        val->type = XIOT_PROPERTY_TYPE_FLOAT;
        uint32_t tmp = READ_U32_BE(payload);
        float f32;
        memcpy(&f32, &tmp, sizeof(float));
        val->f = (double)f32;
        *used_len = 4;
        break;
    case UART_XIOT_FORMAT_NUMBER:
        val->type = XIOT_PROPERTY_TYPE_FLOAT;
        uint8_t bit = payload[0];
        int64_t _n = ((int64_t)(READ_U32_BE(payload+1)) << 32) | (READ_U32_BE(payload + 5));
        val->f = _n / 1.0 / pow(10, bit);
        *used_len = 9;
    //     uint64_t tmp = READ_U64_BE(payload);
    //     memcpy(&val->f, &tmp, sizeof(double));
    //     *used_len = 8;
        break;
    case UART_XIOT_FORMAT_COMBINATION: {
        val->type = XIOT_PROPERTY_TYPE_COMBINATION;

        /* 组合类型格式：[子项数量:1字节][piid:4字节 BE + type:1字节 + 子值...] * N */
        uint16_t comb_offset = 0;
        uint8_t sub_cnt = payload[comb_offset++];

        xiot_props_t *props = (xiot_props_t *)calloc(1, sizeof(xiot_props_t));
        if (!props) {
            return -1;
        }
        val->p = props;
        props->prop_cnt = sub_cnt;

        if (sub_cnt > 0) {
            props->infos = (xiot_prop_info_t *)calloc(sub_cnt, sizeof(xiot_prop_info_t));
            props->vals  = (xiot_prop_val_t *)calloc(sub_cnt, sizeof(xiot_prop_val_t));
            if (!props->infos || !props->vals) {
                if (props->infos) free(props->infos);
                if (props->vals)  free(props->vals);
                free(props);
                val->p = NULL;
                return -1;
            }
        }

        for (uint8_t i = 0; i < sub_cnt; i++) {
            /* 子项 piid（4字节 BE） */
            props->infos[i].did  = global_did_get();
            props->infos[i].piid = READ_U32_BE(&payload[comb_offset]);
            comb_offset += 4;

            /* 子项 type（1字节） */
            uint8_t sub_type = payload[comb_offset++];

            /* 递归解析子值 */
            uint16_t sub_used = 0;
            if (property_value_set(sub_type, &payload[comb_offset], &props->vals[i], &sub_used) != 0) {
                *used_len = comb_offset;
                return -1;
            }
            comb_offset += sub_used;
        }

        *used_len = comb_offset;
        break;
    }
    default:
        return -1;
    }
    return 0;
}


/* 递归释放 property_value_set 解析出的动态内存（STRING/COMBINATION） */
static void property_value_release(xiot_prop_val_t *val)
{
    if (!val) return;
    if (val->type == XIOT_PROPERTY_TYPE_STRING) {
        free(val->s);
        val->s = NULL;
    } else if (val->type == XIOT_PROPERTY_TYPE_COMBINATION) {
        xiot_props_t *props = (xiot_props_t *)val->p;
        if (props) {
            for (int i = 0; i < props->prop_cnt; i++) {
                property_value_release(&props->vals[i]);
            }
            free(props->infos);
            free(props->vals);
            free(props);
        }
        val->p = NULL;
    }
}

#if 0
static void protocol_prop_change_speaker_vol(uint8_t vol)
{
    if (!joyinside_iot_cloud_is_connected() || !global_did_get()) {
        return;
    }
    xiot_prop_info_t info = {0x00};
    xiot_prop_val_t val = {0x00};

    info.did = global_did_get();
    info.siid = XIOT_SRV_SPEAKER;
    info.piid = XIOT_PIID_VOLUNE;
    val.type = UART_XIOT_FORMAT_UINT8;
    val.u = vol;

    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_report = xiot_property_change_message_create(ids, &info, &val, 1);
    xcp_client_send(get_xcp_client_ctx(), prop_report);
    char *prop_string = cJSON_Print(prop_report);
    if (prop_string) {
        joyinside_log_debug("protocol_prop_change: %s", prop_string);
        cJSON_free(prop_string);
    }
    
    cJSON_Delete(prop_report);
    return;
}


static void protocol_prop_change_speaker_mute(int enable)
{
    if (!joyinside_iot_cloud_is_connected() || !global_did_get()) {
        return;
    }
    xiot_prop_info_t info = {0x00};
    xiot_prop_val_t val = {0x00};

    info.did = global_did_get();
    info.siid = AC_SRV_SPEAKER;
    info.piid = AC_PIID_MUTE;
    val.type = UART_XIOT_FORMAT_BOOL;
    val.u = enable?1:0;

    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_report = xiot_property_change_message_create(ids, &info, &val, 1);
    xcp_client_send(get_xcp_client_ctx(), prop_report);
    char *prop_string = cJSON_Print(prop_report);
    if (prop_string) {
        joyinside_log_debug("protocol_prop_change: %s", prop_string);
        cJSON_free(prop_string);
    }
    cJSON_Delete(prop_report);
    return;
}
#endif

void protocol_prop_change_rsp(uint8_t result)
{
    uint8_t payload[1] = {0x00};
    payload[0] = result;
    uart_protocol_raw_send(PROTOCOL_CMD_PROP_CHANGE_REPORT_RSP, payload, 1);
}

void protocol_prop_change(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    if (!iot_cloud_is_connected() || !global_did_get()) {
         protocol_prop_change_rsp(UART_SPEC_RESULT_CODE_FAILED);
        return;
    }

    hal_log_hex_info(payload, payload_len);
    uint16_t offset = 0;
    uint8_t count = payload[offset++];
    if (count == 0) {
        hal_log_err("protocol_prop_change failed, INVALID PARAMETER VALUE; count = %d", count);
        protocol_prop_change_rsp(UART_SPEC_RESULT_CODE_FAILED);
        return;
    }

    xiot_prop_info_t *infos = calloc(count, sizeof(xiot_prop_info_t));
    if (!infos) {
        protocol_prop_change_rsp(UART_SPEC_RESULT_CODE_FAILED);
        hal_log_err("OOM at alloc infos mem in prop change.");
        return;
    }
    xiot_prop_val_t *vals = calloc(count, sizeof(xiot_prop_val_t));
    if (!vals) {
        protocol_prop_change_rsp(UART_SPEC_RESULT_CODE_FAILED);
        hal_log_err("OOM at alloc vals mem in prop change.");
        free(infos);
        return;
    }


    for (uint8_t i = 0; i < count; i++) {
        infos[i].did = global_did_get();
        infos[i].siid = READ_U32_BE(&payload[offset]);
        offset += 4;
        infos[i].piid = READ_U32_BE(&payload[offset]);
        offset += 4;
        
        uint8_t type = payload[offset++];
        
        uint16_t used_len = 0;
        property_value_set(type, &payload[offset], &vals[i], &used_len);
        offset += used_len;
    }
    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_report = xiot_property_change_message_create(ids, infos, vals, count);
    xcp_client_send(get_xcp_client_ctx(), prop_report);
    // hal_log_debug("protocol_prop_change: %s", cJSON_Print(prop_report));

    for (int i = 0; i < count; i++) {
        property_value_release(&vals[i]);
    }

    free(infos);
    free(vals);
    cJSON_Delete(prop_report);

    protocol_prop_change_rsp(0);
}

void protocol_event_notify_rsp(uint8_t result)
{
    uint8_t payload[1] = {0x00};
    payload[0] = result;
    //uart_protocol_send(PROTOCOL_CMD_EVENT_TRIGGER_REPORT_RSP, 0, payload, 1, 0, NULL, NULL);
    uart_protocol_raw_send(PROTOCOL_CMD_EVENT_TRIGGER_REPORT_RSP, payload, 1);
}

void protocol_event_notify(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    if (!iot_cloud_is_connected() || !global_did_get()) {
        protocol_event_notify_rsp(UART_SPEC_RESULT_CODE_FAILED);
        return;
    }
    xiot_prop_arg_t *arg = NULL;

    uint16_t offset = 0;
    uint32_t siid = READ_U32_BE(&payload[offset]);
    offset += 4;

    uint32_t eiid = READ_U32_BE(&payload[offset]);
    offset += 4;
    uint8_t count = payload[offset++];
  
    if (count == 0) {
        hal_log_err("protocol_event_notify failed, INVALID PARAMETER VALUE; count = %d", count);
        protocol_event_notify_rsp(UART_SPEC_RESULT_CODE_FAILED);
        return;
    }
    arg = heap_caps_malloc(count * sizeof(xiot_prop_arg_t), MALLOC_CAP_SPIRAM);
    if (!arg) {
        hal_log_err("OOM event notify heap_caps_malloc mem failed");
        protocol_event_notify_rsp(UART_SPEC_RESULT_CODE_FAILED);
        return;
    }
    
    for (int i = 0; i < count; i++) {
        (arg + i)->info.piid = READ_U32_BE(&payload[offset]);
        offset += 4;
        uint8_t type = payload[offset++];
        uint16_t used_len = 0;
        (arg + i)->vals = calloc(1, sizeof(xiot_prop_val_t));
        property_value_set(type, &payload[offset], (arg + i)->vals, &used_len);
        (arg + i)->val_cnt = 1;
        offset += used_len;
    }

    uint8_t result = UART_SPEC_RESULT_CODE_SUCCESS;
    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *event_report = xiot_event_occurred_message_create(ids, global_did_get(), siid, eiid, arg, count);
    if (xcp_client_send(get_xcp_client_ctx(), event_report) == -1) {
        result = UART_SPEC_RESULT_CODE_FAILED;
    }

    for (int i = 0; i < count; i++) {
        free((arg + i)->vals);
    }
    if (arg) {
        free(arg);
    }

    cJSON_Delete(event_report);
    protocol_event_notify_rsp(result);
}

void protocol_prop_notify_rsp(uint8_t result)
{
    uint8_t payload[1] = {0x00};
    payload[0] = result;
    //uart_protocol_send(PROTOCOL_CMD_PROP_NOTIFY_REPORT_RSP, 0, payload, 1, 0, NULL, NULL);
    uart_protocol_raw_send(PROTOCOL_CMD_PROP_NOTIFY_REPORT_RSP, payload, 1);
}

// static uint64_t last_prop_notify_timestamp = 0;

void protocol_prop_notify(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    if (!iot_cloud_is_connected() || !global_did_get()) {
        protocol_prop_notify_rsp(UART_SPEC_RESULT_CODE_FAILED);
        return;
    }
#if 0
    uint64_t now_time = hal_get_timestamp_sec();
    uint64_t report_diff_time = now_time - last_prop_notify_timestamp;
    if (last_prop_notify_timestamp != 0 && report_diff_time <= 60) {
        hal_log_warn("the time difference was too small(last: %ld, now: %ld, diff value:%ld)", 
                last_prop_notify_timestamp, 
                now_time, 
                report_diff_time);
        return;
    }
    last_prop_notify_timestamp = now_time;
#endif

    uint8_t result = UART_SPEC_RESULT_CODE_SUCCESS;
    uint16_t offset = 0;
    uint8_t count = payload[offset++];

    if (count == 0) {
        hal_log_err("protocol_prop_notify failed, INVALID PARAMETER VALUE; count = %d", count);
        protocol_prop_notify_rsp(UART_SPEC_RESULT_CODE_UNKNOWN_ERR);
        return;
    }
    
    xiot_prop_info_t *infos = calloc((count + 7), sizeof(xiot_prop_info_t));
    if (!infos) {
        hal_log_err("calloc failed");
        return;
    }
    xiot_prop_val_t *vals = calloc((count + 7),  sizeof(xiot_prop_val_t));
    if (!vals) {
        hal_log_err("calloc failed");
        free(infos);
        return;
    }


    infos[0].did = global_did_get();
    infos[0].siid = XIOT_SRV_DEV_INFO;
    infos[0].piid = XIOT_PROP_FIRM;
    vals[0].type = XIOT_PROPERTY_TYPE_STRING;
    vals[0].s = strdup(FIRM_VERSION);

    infos[1].did = global_did_get();
    infos[1].siid = XIOT_SRV_DEV_INFO;
    infos[1].piid = XIOT_PROP_OEM;
    vals[1].type = XIOT_PROPERTY_TYPE_STRING;
    vals[1].s = strdup(OEM_ID);

    infos[2].did = global_did_get();
    infos[2].siid = XIOT_SRV_DEV_INFO;
    infos[2].piid = XIOT_PROP_HW_VERSION;
    vals[2].type = XIOT_PROPERTY_TYPE_STRING;
    vals[2].s = strdup(HARDWARE_VERSION);

    char ip_addr[32] = {0};
    wifi_manager_get_ip(ip_addr, sizeof(ip_addr));
    infos[3].did = global_did_get();
    infos[3].siid = XIOT_SRV_WIFI_CONNECTIVITY;
    infos[3].piid = XIOT_PIID_IPV4_ADDR;
    vals[3].type = XIOT_PROPERTY_TYPE_STRING;
    vals[3].s = strdup(ip_addr);

    char mac[32] = {0};
    wifi_manager_get_mac(mac, sizeof(mac));
    infos[4].did = global_did_get();
    infos[4].siid = XIOT_SRV_WIFI_CONNECTIVITY;
    infos[4].piid = XIOT_PIID_MAC_ADDR;
    vals[4].type = XIOT_PROPERTY_TYPE_STRING;
    vals[4].s = strdup(mac);

    char submask[32] = {0};
    wifi_manager_get_netmask(submask, sizeof(submask));
    infos[5].did = global_did_get();
    infos[5].siid = XIOT_SRV_WIFI_CONNECTIVITY;
    infos[5].piid = XIOT_PIID_IPV4_SUBNET_MASK;
    vals[5].type = XIOT_PROPERTY_TYPE_STRING;
    vals[5].s = strdup(submask);

    infos[6].did = global_did_get();
    infos[6].siid = XIOT_SRV_WIFI_CONNECTIVITY;
    infos[6].piid = XIOT_PIID_RSSI;
    vals[6].type = XIOT_PROPERTY_TYPE_INT8;
    vals[6].i = wifi_manager_get_rssi();
    
    for (uint8_t i = 0; i < count; i++) {
        infos[i+7].did = global_did_get();
        infos[i+7].siid = READ_U32_BE(&payload[offset]);
        offset += 4;
        infos[i+7].piid = READ_U32_BE(&payload[offset]);
        offset += 4;
        
        uint8_t type = payload[offset++];
        
        uint16_t used_len = 0;
        property_value_set(type, &payload[offset], &vals[i+7], &used_len);
        offset += used_len;
    }

    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_report = xiot_property_notify_message_create(ids, infos, vals, count + 7);
    if (xcp_client_send(get_xcp_client_ctx(), prop_report) == -1) {
        result = UART_SPEC_RESULT_CODE_FAILED;
        reset_req_notify_all_timeout(15*60); //notify failed, retry 15m
    } else {
        reset_req_notify_all_timeout(3*60*60); //notify success, retry 3hour
    }
    // char *prop_string = cJSON_Print(prop_report);
    // if (prop_string) {
    //     hal_log_debug("protocol_prop_change: %s", prop_string);
    //     cJSON_free(prop_string);
    // }

    for (int i = 0; i < count+7; i++) {
        if (vals[i].type == XIOT_PROPERTY_TYPE_STRING) {
            if (vals[i].s) {
                free(vals[i].s);
            }
        }
    }
    free(infos);
    free(vals);

    cJSON_Delete(prop_report);
    protocol_prop_notify_rsp(result);

    // device_timer_notify(get_xcp_client_ctx());
}

/**
 * @brief down
 * 
 */

#define PROTOCOL_COUNT_BYTE_SIZE                (1)
#define PROTOCOL_SIID_BYTE_SIZE                 (4)
#define PROTOCOL_PIID_BYTE_SIZE                 (4)
#define PROTOCOL_AIID_BYTE_SIZE                 (4)
#define PROTOCOL_TYPE_BYTE_SIZE                 (1)
#define PROTOCOL_PROP_READ_RESULT_TIMEOUT       (1000)
#define PROTOCOL_PROP_WRITE_RESULT_TIMEOUT      (1000)
#define PROTOCOL_PROP_INVOKE_ACTION_TIMEOUT     (1000)

#include "object_model.h"

int read_result_generate(int8_t code, uint8_t type, uint8_t *payload, xiot_prop_result_t *result, uint16_t *used_len)
{
    if (!payload || !result || !used_len) {
        return -1;
    }
    *used_len = 0;
    if (code == 0) {
        int ret = property_value_set(type, payload, &result->val, used_len);
        if (ret != 0) {
            result_code_parse(ret, result);
        } else {
            result->status = 0;
            result->description = "OK";
        }
    } else {
        result_code_parse(code, result);
    }
    return 0;
}

void protocol_prop_read_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    if (user_data == NULL) {
        hal_log_err("protocol_prop_read_rsp_cb: user_data is NULL");
        return;
    }

    protocol_result_t *p_result = (protocol_result_t *)user_data;

    uint16_t offset = 0; uint8_t i = 0;
    uint8_t count = payload[offset++];

    for (i = 0; i < count; i++) {

        int index = p_result->index++;
        xiot_prop_info_t *info = p_result->infos + index;
        xiot_prop_result_t *result = p_result->prop_result + index;

        info->did = global_did_get();
        info->siid = READ_U32_BE(&payload[offset]);
        offset += 4;
        info->piid = READ_U32_BE(&payload[offset]);
        offset += 4;
        
        int8_t code = (int8_t)payload[offset++];

        uint8_t type = payload[offset++];

        hal_log_debug(">>>> type = %d", type);
        
        uint16_t used_len = 0;
        read_result_generate(code, type, &payload[offset], result, &used_len);
        offset += used_len;
    }

    cJSON *prop_result = xiot_property_read_result_iq_create(p_result->id, p_result->infos, p_result->prop_result, p_result->index);
    xcp_client_send(get_xcp_client_ctx(), prop_result);
    protocol_result_release(p_result);
    cJSON_Delete(prop_result);

    return;
}

void protocol_prop_read(const char *id, xiot_query_read_prop_params_t *read_prop_params)
{
    int prop_cnt = read_prop_params->prop_cnt;

    protocol_result_t *p_result = malloc(sizeof(protocol_result_t) + \
                                                    prop_cnt * sizeof(xiot_prop_info_t) + \
                                                    prop_cnt * sizeof(xiot_prop_result_t));
    
    if (!p_result) {
        hal_log_err("OOM at alloc read properties result.");
        return;
    }
    memset(p_result, 0x00, sizeof(protocol_result_t) + (prop_cnt * sizeof(xiot_prop_info_t)) + (prop_cnt * sizeof(xiot_prop_result_t)));
    p_result->id = strdup(id);
    p_result->index = 0;
    p_result->infos = (xiot_prop_info_t *)((uint8_t *)p_result + sizeof(protocol_result_t));
    p_result->prop_result = (xiot_prop_result_t *)((uint8_t *)p_result + sizeof(protocol_result_t) + prop_cnt * sizeof(xiot_prop_info_t) );
    p_result->result_type = SPEC_PROTOCOL_RESULT_PROP;

    uint8_t *payload = calloc(PROTOCOL_PAYLOAD_MAX_SZIE, sizeof(uint8_t));
    if (payload == NULL) {
        hal_log_err("protocol_prop_read: calloc failed");
        free(p_result->id);
        free(p_result);
        return;
    }

    int i;
    uint16_t offset = 0;
    uint16_t protocol_cnt = 0;
    offset += 1;
    for(i = 0; i < prop_cnt; i++) {
        xiot_prop_info_t *info = read_prop_params->info + i;
        switch (info->siid)
        {
        case XIOT_SRV_DEV_INFO: 
        {
            switch (info->piid)
            {
            case XIOT_PROP_FIRM:
                (p_result->infos + p_result->index)->did = global_did_get();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = 0;
                (p_result->prop_result + p_result->index)->description = "OK";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_STRING;
                (p_result->prop_result + p_result->index)->val.s = strdup(FIRM_VERSION);
                p_result->index ++;
                break;
            case XIOT_PROP_OEM:
                (p_result->infos + p_result->index)->did = global_did_get();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = 0;
                (p_result->prop_result + p_result->index)->description = "OK";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_STRING;
                (p_result->prop_result + p_result->index)->val.s = strdup(OEM_ID);
                p_result->index ++;
                break;
            case XIOT_PROP_HW_VERSION:
                (p_result->infos + p_result->index)->did = global_did_get();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = 0;
                (p_result->prop_result + p_result->index)->description = "OK";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_STRING;
                (p_result->prop_result + p_result->index)->val.s = strdup(HARDWARE_VERSION);
                p_result->index ++;
                break;
            default:
            {
                (p_result->infos + p_result->index)->did = global_did_get();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = -1;
                (p_result->prop_result + p_result->index)->description = "Not support this piid";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
                p_result->index ++;
            }break;
            }
        }break;
        case XIOT_SRV_WIFI_CONNECTIVITY:
        {
            switch (info->piid)
            {
            case XIOT_PIID_IPV4_ADDR:
            {
                char ip[32] = {0};
                wifi_manager_get_ip(ip, sizeof(ip));
                (p_result->infos + p_result->index)->did = global_did_get();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = 0;
                (p_result->prop_result + p_result->index)->description = "OK";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_STRING;
                (p_result->prop_result + p_result->index)->val.s = strdup(ip);
                p_result->index ++;
            }break;
            case XIOT_PIID_IPV4_SUBNET_MASK:
            {
                char mask[32] = {0};
                wifi_manager_get_netmask(mask, sizeof(mask));
                (p_result->infos + p_result->index)->did = global_did_get();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = 0;
                (p_result->prop_result + p_result->index)->description = "OK";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_STRING;
                (p_result->prop_result + p_result->index)->val.s = strdup(mask);
                p_result->index ++;
            }break;
            case XIOT_PIID_MAC_ADDR:
            {
                char mac[32] = {0};
                wifi_manager_get_mac(mac, sizeof(mac));
                (p_result->infos + p_result->index)->did = global_did_get();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = 0;
                (p_result->prop_result + p_result->index)->description = "OK";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_STRING;
                (p_result->prop_result + p_result->index)->val.s = strdup(mac);
                p_result->index ++;
            }break;
            case XIOT_PIID_RSSI:
            {
                (p_result->infos + p_result->index)->did = global_did_get();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = 0;
                (p_result->prop_result + p_result->index)->description = "OK";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_INT8;
                (p_result->prop_result + p_result->index)->val.i = wifi_manager_get_rssi();
                p_result->index ++;
            }break;
            default:
            {
                (p_result->infos + p_result->index)->did = global_did_get();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = -1;
                (p_result->prop_result + p_result->index)->description = "Not support this piid";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
                p_result->index ++;
            }break;
            }
        }break;
        case XIOT_SRV_TIMER:
        {
            (p_result->infos + p_result->index)->did = global_did_get();
            (p_result->infos + p_result->index)->siid = info->siid;
            (p_result->infos + p_result->index)->piid = info->piid;
            timer_prop_read(id, info->siid, info->piid, (p_result->prop_result + p_result->index));
            p_result->index ++;
        }break;
        default:
            //Set default value
            PAYLOAD_SET_UINT32(payload, offset, info->siid);
            PAYLOAD_SET_UINT32(payload, offset, info->piid);
            protocol_cnt++;
            break;
        }
    }
    if (protocol_cnt > 0) {
        payload[0] = protocol_cnt;
        if (!uart_protocol_send(PROTOCOL_CMD_PROP_READ, PROTOCOL_CMD_PROP_READ_RSP, 
                    payload, offset, PROTOCOL_PROP_READ_RESULT_TIMEOUT, protocol_prop_read_rsp_cb, (void *)p_result)) {
            //Uart send failed, return the busy info to cloud
            for ( i = 0; i < prop_cnt; i++) {
                xiot_prop_info_t *info = read_prop_params->info + i;
                if (info->siid == XIOT_SRV_DEV_INFO || info->siid == XIOT_SRV_OTA || 
                    info->siid == XIOT_SRV_OTA || info->siid == XIOT_SRV_WIFI_CONNECTIVITY) {
                        continue;
                    }
                (p_result->infos + p_result->index)->did = global_did_get();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = -7;
                (p_result->prop_result + p_result->index)->description = "Busy";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
                p_result->index ++;
            }
            cJSON *prop_result = xiot_property_read_result_iq_create(p_result->id, p_result->infos, p_result->prop_result, p_result->index);
            xcp_client_send(get_xcp_client_ctx(), prop_result);
            protocol_result_release(p_result);
            cJSON_Delete(prop_result);
        }
    } else {
        cJSON *prop_result = xiot_property_read_result_iq_create(p_result->id, p_result->infos, p_result->prop_result, p_result->index);
        xcp_client_send(get_xcp_client_ctx(), prop_result);
        protocol_result_release(p_result);
        cJSON_Delete(prop_result);
    }
    free(payload);
    return;
}

uint16_t value_to_protocol(xiot_prop_val_t *val, uint8_t *payload)
{
    uint16_t offset = 0;
    switch (val->type) {
    case XIOT_PROPERTY_TYPE_BOOL:
        payload[offset++] = UART_XIOT_FORMAT_BOOL;
        payload[offset++] = val->u ? 1 : 0;
        break;
    case XIOT_PROPERTY_TYPE_UINT8:
        payload[offset++] = UART_XIOT_FORMAT_UINT8;
        payload[offset++] = (uint8_t)val->u;
        break;
    case XIOT_PROPERTY_TYPE_UINT16:
        payload[offset++] = UART_XIOT_FORMAT_UINT16;
        PAYLOAD_SET_UINT16(payload, offset, (uint16_t)val->u);
        break;
    case XIOT_PROPERTY_TYPE_UINT32:
        payload[offset++] = UART_XIOT_FORMAT_UINT32;
        PAYLOAD_SET_UINT32(payload, offset, (uint32_t)val->u);
        break;
    case XIOT_PROPERTY_TYPE_INT8:
        payload[offset++] = UART_XIOT_FORMAT_INT8;
        payload[offset++] = (int8_t)val->i;
        break;
    case XIOT_PROPERTY_TYPE_INT16:
        payload[offset++] = UART_XIOT_FORMAT_INT16;
        PAYLOAD_SET_I16(payload, offset, (int16_t)val->i);
        break;
    case XIOT_PROPERTY_TYPE_INT32:
        payload[offset++] = UART_XIOT_FORMAT_INT32;
        PAYLOAD_SET_I32(payload, offset, (int32_t)val->i);
        break;
 
    case XIOT_PROPERTY_TYPE_FLOAT:
#if 0
        
        payload[offset++] = UART_XIOT_FORMAT_FLOAT;
        PAYLOAD_SET_FLOAT(payload, offset, val->f);
        break;
#endif
    case XIOT_PROPERTY_TYPE_NUMBER:
         //为了兼容MCU的处理能力，把下行的Flaot都使用数值的方式进行下发处理
        payload[offset++] = UART_XIOT_FORMAT_NUMBER;
        payload[offset++] = 6;
        int64_t __value = (int64_t)(val->f * 1000000);
        PAYLOAD_SET_I32(payload, offset, (int32_t)(__value >> 32));
        PAYLOAD_SET_I32(payload, offset, (int32_t)__value);
        //PAYLOAD_SET_DOUBLE(payload, offset, val->f);
        //joyinside_log_debug("Number value: %f, %ld", val->f, val->i64);
        //joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, &payload[offset-8], 8);
        break;
     case XIOT_PROPERTY_TYPE_STRING:
        payload[offset++] = UART_XIOT_FORMAT_STRING;
        uint16_t str_len = strlen(val->s);
        PAYLOAD_SET_UINT16(payload, offset, str_len);
        memcpy(&payload[offset], val->s, str_len);
        offset += str_len;
        break;
    case XIOT_PROPERTY_TYPE_COMBINATION: {
        payload[offset++] = UART_XIOT_FORMAT_COMBINATION;
        xiot_props_t *props = (xiot_props_t *)val->p;
        if (!props || props->prop_cnt <= 0) {
            /* 空的组合类型：子项数量置 0 */
            payload[offset++] = 0;
            break;
        }
        /* 子项数量 */
        payload[offset++] = (uint8_t)props->prop_cnt;
        /* 逐个子项编码：piid(4字节) + 递归编码子值 */
        for (int i = 0; i < props->prop_cnt; i++) {
            PAYLOAD_SET_UINT32(payload, offset, props->infos[i].piid);
            offset += value_to_protocol(&props->vals[i], &payload[offset]);
        }
        break;
    }
    default:
        return 0;
    }
    return offset;
}

void protocol_prop_write_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    if (user_data == NULL) {
        hal_log_err("user_data(protocol_result_t) is NULL");
        return;
    }

    protocol_result_t *p_result = (protocol_result_t *)user_data;

    uint16_t offset = 0;
    uint8_t count = payload[offset++];

    for (uint8_t i = 0; i < count; i++) {
        int index = p_result->index;
        xiot_prop_info_t *info = p_result->infos + index;
        xiot_prop_result_t *result = p_result->prop_result + index;
        info->did = global_did_get();
        info->siid = READ_U32_BE(&payload[offset]);
        offset += 4;
        info->piid = READ_U32_BE(&payload[offset]);
        offset += 4;

        int err_code = (int8_t)payload[offset++];
        result_code_parse(err_code, result);
        p_result->index += 1;
    }

    cJSON *write_result = xiot_property_write_result_iq_create(p_result->id, p_result->infos, p_result->prop_result, p_result->index);
    xcp_client_send(get_xcp_client_ctx(), write_result);

    cJSON_Delete(write_result);

    protocol_result_release(p_result);
}

void protocol_prop_write(const char *id, xiot_query_write_prop_params_t *write_prop_params)
{
    if (!id || !write_prop_params) {
        return;
    }
    int prop_cnt = write_prop_params->prop_cnt, i;

    protocol_result_t *p_result = calloc(1, sizeof(protocol_result_t) + 
                                                    (prop_cnt * sizeof(xiot_prop_info_t)) +
                                                    (prop_cnt * sizeof(xiot_prop_result_t)));
    if (!p_result) {
        hal_log_err("OOM at alloc spec_protocol result int propties_write.");
        return;
    }
    p_result->id = strdup(id);
    p_result->index = 0;
    p_result->infos = (xiot_prop_info_t *)(((uint8_t *)p_result) + sizeof(protocol_result_t));
    p_result->prop_result = (xiot_prop_result_t *)(((uint8_t *)p_result) + sizeof(protocol_result_t) + prop_cnt * sizeof(xiot_prop_info_t));
    p_result->result_type = SPEC_PROTOCOL_RESULT_PROP;

    uint8_t *payload = calloc(PROTOCOL_PAYLOAD_MAX_SZIE, sizeof(uint8_t));
    if (payload == NULL) {
        hal_log_err("calloc failed");
        free(p_result);
        return;
    }
    memset(payload, 0, PROTOCOL_PAYLOAD_MAX_SZIE);

    uint16_t offset = 0;
    uint16_t protocol_cnt = 0;
    offset += 1;
    for (i = 0; i < prop_cnt; i++) {
        xiot_prop_info_t *info = write_prop_params->info + i;
        xiot_prop_val_t *val = write_prop_params->vals + i;
        /* 模组端处理 */
        if (info->siid == XIOT_SRV_TIMER) {
            p_result->infos[p_result->index].did = global_did_get();
            p_result->infos[p_result->index].siid = info->siid;
            p_result->infos[p_result->index].piid = info->piid;
            p_result->prop_result[p_result->index].status = 0;
            p_result->prop_result[p_result->index].description = "OK";

            device_timer_write(id, info->siid, info->piid, val, (p_result->prop_result + p_result->index));
            p_result->index += 1;

        } else {
            /* MCU端处理 */
            PAYLOAD_SET_UINT32(payload, offset, info->siid);
            PAYLOAD_SET_UINT32(payload, offset, info->piid);
            offset += value_to_protocol(val, &payload[offset]);
            protocol_cnt++;
        }
    }

    if (protocol_cnt > 0) { //有一部分需要MCU处理，所以需要等MCU的回复后，再发送
        payload[0] = protocol_cnt;
        hal_log_hex_err(payload, offset);
        if (!uart_protocol_send(PROTOCOL_CMD_METHOD_WEITE, PROTOCOL_CMD_METHOD_WRITE_RSP, 
                payload, offset, PROTOCOL_PROP_WRITE_RESULT_TIMEOUT, protocol_prop_write_rsp_cb, (void *)p_result)) {
            for ( i = 0; i < prop_cnt; i++) {
                xiot_prop_info_t *info = write_prop_params->info + i;
                if (info->siid == XIOT_SRV_DEV_INFO || info->siid == XIOT_SRV_OTA || 
                    info->siid == XIOT_SRV_OTA || info->siid == XIOT_SRV_WIFI_CONNECTIVITY) {
                        continue;
                    }
                (p_result->infos + p_result->index)->did = global_did_get();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = -7;
                (p_result->prop_result + p_result->index)->description = "Busy";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
                p_result->index ++;
            }
            cJSON *write_result = xiot_property_write_result_iq_create(p_result->id, p_result->infos, 
                                                                        p_result->prop_result, p_result->index);
            xcp_client_send(get_xcp_client_ctx(), write_result);
            cJSON_Delete(write_result);
            protocol_result_release(p_result);
            p_result = NULL;
        }
    } else {
        //全部由模组处理的数据，直接由模组返回
        cJSON *write_result = xiot_property_write_result_iq_create(p_result->id, p_result->infos, p_result->prop_result, p_result->index);
        xcp_client_send(get_xcp_client_ctx(), write_result);
        cJSON_Delete(write_result);
        protocol_result_release(p_result);
        p_result = NULL;
    }
    free(payload);
}

void protocol_invoke_action_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    if (user_data == NULL) {
        hal_log_err("user_data(msg_id) is NULL");
        return ;
    }

    protocol_result_t *p_result = (protocol_result_t *)user_data;
    char *ids = p_result->id;

    uint16_t offset = 0;
    
    xiot_action_result_t results = {0};
    results.action.info.did = global_did_get();
    results.action.info.siid = READ_U32_BE(&payload[offset]);
    offset += 4;
    results.action.info.aiid = READ_U32_BE(&payload[offset]);
    offset += 4;
    int8_t code = (int8_t)payload[offset++];
    action_result_code_parse(code, &results);
    hal_log_debug("code:%d", code);
    results.action.arg_cnt = payload[offset++];
    if (results.action.arg_cnt == 0) {
        results.action.args = NULL;
    } else {
        results.action.args = calloc(results.action.arg_cnt, sizeof(xiot_prop_arg_t));
        if (results.action.args == NULL) {
            hal_log_err("calloc failed");
            return;
        }
        for (int i = 0; i < results.action.arg_cnt; i++) {
            results.action.args[i].info.piid = READ_U32_BE(&payload[offset]);
            offset += 4;
            uint8_t type = payload[offset++];
            uint16_t used_len = 0;
            results.action.args[i].val_cnt = 1;
            results.action.args[i].vals = malloc(sizeof(xiot_prop_val_t));
            property_value_set(type, &payload[offset], &results.action.args[i].vals[0], &used_len);
            offset += used_len;
        }
    }

    cJSON *action_result = xiot_action_result_iq_create(ids, &results, 1);
    xcp_client_send(get_xcp_client_ctx(), action_result);
    xiot_action_result_release(&results);
    cJSON_Delete(action_result);
    protocol_result_release(p_result);
}

void protocol_invoke_action(const char *id, xiot_query_action_params_t *action_in)
{
    // int action_cnt = (uint8_t)action_in->action_cnt;

    protocol_result_t *p_result = calloc(1, sizeof(protocol_result_t));
    if (!p_result) {
        hal_log_err("calloc failed");
        return;
    }
    p_result->id = strdup(id);
    p_result->index = 0;
    p_result->infos = NULL;
    p_result->action_result = NULL;
    p_result->result_type = SPEC_PROTOCOL_RESULT_ACTION;

    uint8_t *payload = calloc(PROTOCOL_PAYLOAD_MAX_SZIE, sizeof(uint8_t));
    if (payload == NULL) {
        hal_log_err("calloc failed");
        free(p_result);
        return;
    }

    uint16_t offset = 0;
    PAYLOAD_SET_UINT32(payload, offset, action_in->actions[0].info.siid);
    PAYLOAD_SET_UINT32(payload, offset, action_in->actions[0].info.aiid);
    int prop_cnt = action_in->actions[0].arg_cnt;
    payload[offset++] = (uint8_t)prop_cnt;
    for (int i = 0; i < prop_cnt; i++) {
        PAYLOAD_SET_UINT32(payload, offset, action_in->actions[0].args[i].info.piid);
        offset += value_to_protocol(action_in->actions[0].args[i].vals, &payload[offset]);
    }
    if (!uart_protocol_send(PROTOCOL_CMD_METHOD_INVOKE_ACTION, PROTOCOL_CMD_METHOD_INVOKE_ACTION_RSP, 
        payload, offset, PROTOCOL_PROP_INVOKE_ACTION_TIMEOUT, protocol_invoke_action_rsp_cb, (void *)p_result)) {
        //Send failed
        xiot_action_result_t results = {0};
        results.status = -7;
        results.description = "BUSY";
        results.action.arg_cnt = 0;
        results.action.args = NULL;
        results.action.info = action_in->actions[0].info;

        cJSON *action_result = xiot_action_result_iq_create(id, &results, 1);
        xcp_client_send(get_xcp_client_ctx(), action_result);
        xiot_action_result_release(&results);
        cJSON_Delete(action_result);
        protocol_result_release(p_result);
        p_result = NULL;

    }
    free(payload);
}

void protocol_req_notify_all()
{
    //uart_protocol_send(PROTOCOL_CMD_REQ_PROP_NOTIFY_ALL, 0, NULL, 0, 0, NULL, NULL);
    uart_protocol_raw_send(PROTOCOL_CMD_REQ_PROP_NOTIFY_ALL, NULL, 0);
}

void protocol_req_notify_all_resp_cb(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    hal_log_debug("Notify all uart resp result: %02x", payload[0]);
    reset_req_notify_all_timeout(15*60);    //15m req next
}




