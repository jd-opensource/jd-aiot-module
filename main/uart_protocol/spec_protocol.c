#include <stdint.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "xiot_protocol.h"
#include "xcp_client.h"
#include "cloud.h"

#include "dev_info.h"
#include "protocol.h"
#include "joyinside_format.h"
#include "joyinside_log.h"
#include "joyinside_common.h"
#include "uart_handler.h"
#include "spec_protocol.h"

#include "wifi_manager.h"
//#include "esp_board_init.h"
#include "board.h"

#include "object_model.h"

#include "version.h"

#include "math.h"


#define SPEC_PROTOCOL_RESULT_PROP       0
#define SPEC_PROTOCOL_RESULT_ACTION     1

/* 组合类型(COMBINATION)允许的最大嵌套深度。
 * 顶层组合位于 depth 0；每向内嵌套一层 depth 加 1。
 * 取值 N 表示最多允许 N 层组合嵌套（即最深 depth 为 N）：
 *   0 -> 组合不可嵌套（组合的子项不能再是组合）
 *   1 -> 允许一层嵌套（组合里可再套一层组合，但到此为止）
 * 用于防止深层嵌套报文导致递归栈溢出。 */
#define PROP_VALUE_MAX_COMB_DEPTH       1

typedef struct {
    char *id;
    int index;
    int cap;
    xiot_prop_info_t *infos;
    int result_type;
    union {
        xiot_prop_result_t *prop_result;
        xiot_action_result_t *action_result;
    };
} protocol_result_t;

extern void joyinside_set_vol(int vol);
extern void audio_enable(bool enable);
extern bool get_audio_enable();

static void property_value_release(xiot_prop_val_t *val);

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
                /* 释放 STRING/COMBINATION 等动态内存 */
                property_value_release(&p_result->prop_result[i].val);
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

static int property_value_set_impl(uint8_t type, uint8_t *payload, uint16_t remain, xiot_prop_val_t *val, uint16_t *used_len, int depth)
{
    if (!payload || !val || !used_len) {
        return UART_PROTOCOL_ERR_INTERNAL;
    }
    *used_len = 0;

    switch (type) 
    {
    case UART_XIOT_FORMAT_BOOL:
        if (remain < 1) return UART_PROTOCOL_ERR_INTERNAL;
        val->type = XIOT_PROPERTY_TYPE_BOOL;
        val->u = (uint8_t)payload[0];
        *used_len = 1;
        break;
    case UART_XIOT_FORMAT_UINT8:
    if (remain < 1) return UART_PROTOCOL_ERR_INTERNAL;
        val->type = XIOT_PROPERTY_TYPE_UINT8;
        val->u = (uint32_t)payload[0];
        *used_len = 1;
        break;
    case UART_XIOT_FORMAT_UINT16:
        if (remain < 2) return UART_PROTOCOL_ERR_INTERNAL;
        val->type = XIOT_PROPERTY_TYPE_UINT16;
        val->u = (uint32_t)READ_U16_BE(payload);
        *used_len = 2;
        break;
    case UART_XIOT_FORMAT_UINT32:
        if (remain < 4) return UART_PROTOCOL_ERR_INTERNAL;
        val->type = XIOT_PROPERTY_TYPE_UINT32;
        val->u = (uint32_t)READ_U32_BE(payload);
        *used_len = 4;
        break;
    case UART_XIOT_FORMAT_INT8:
        if (remain < 1) return UART_PROTOCOL_ERR_INTERNAL;
        val->type = XIOT_PROPERTY_TYPE_INT8;
        val->i = (int8_t)payload[0];
        *used_len = 1;
        break;
    case UART_XIOT_FORMAT_INT16:
        if (remain < 2) return UART_PROTOCOL_ERR_INTERNAL;
        val->type = XIOT_PROPERTY_TYPE_INT16;
        val->i = (int16_t)READ_I16_BE(payload);
        *used_len = 2;
        break;
    case UART_XIOT_FORMAT_INT32:
        if (remain < 4) return UART_PROTOCOL_ERR_INTERNAL;
        val->type = XIOT_PROPERTY_TYPE_INT32;
        val->i = (int32_t)READ_I32_BE(payload);
        *used_len = 4;
        break;
    case UART_XIOT_FORMAT_STRING:
        if (remain < 1) return UART_PROTOCOL_ERR_INTERNAL;
        val->type = XIOT_PROPERTY_TYPE_STRING;
        uint8_t len = payload[0];
        if (remain < (uint16_t)(1 + len)) return UART_PROTOCOL_ERR_INTERNAL;
        val->s = heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM);
        if (!val->s) return UART_PROTOCOL_ERR_INTERNAL;
        memset(val->s, 0, len + 1);        
        memcpy(val->s, payload + 1, len);
        val->s[len] = '\0';
        *used_len = 1 + len;
        break;
    case UART_XIOT_FORMAT_FLOAT:
        if (remain < 4) return UART_PROTOCOL_ERR_INTERNAL;
        val->type = XIOT_PROPERTY_TYPE_FLOAT;
        uint32_t tmp = READ_U32_BE(payload);
        float f32;
        memcpy(&f32, &tmp, sizeof(float));
        val->f = (double)f32;
        *used_len = 4;
        break;
    case UART_XIOT_FORMAT_NUMBER:
        if (remain < 9) return UART_PROTOCOL_ERR_INTERNAL;
        val->type = XIOT_PROPERTY_TYPE_NUMBER;
        uint8_t bit = payload[0];
        int64_t _n = ((int64_t)(READ_U32_BE(payload+1)) << 32) | (READ_U32_BE(payload + 5));
        val->f = _n / 1.0 / pow(10, bit);
        *used_len = 9;
    //     uint64_t tmp = READ_U64_BE(payload);
    //     memcpy(&val->f, &tmp, sizeof(double));
    //     *used_len = 8;
        break;
    case UART_XIOT_FORMAT_COMBINATION: {
        if (depth > PROP_VALUE_MAX_COMB_DEPTH) return UART_PROTOCOL_ERR_INTERNAL; /* 组合类型嵌套超限 */
        if (remain < 1) return UART_PROTOCOL_ERR_INTERNAL;
        val->type = XIOT_PROPERTY_TYPE_COMBINATION;

        /* 组合类型格式：[子项数量:1字节][piid:4字节 BE + type:1字节 + 子值...] * N */
        uint16_t comb_offset = 0;
        uint8_t sub_cnt = payload[comb_offset++];

        xiot_props_t *props = (xiot_props_t *)heap_caps_malloc(sizeof(xiot_props_t), MALLOC_CAP_SPIRAM);
        if (!props) {
            return UART_PROTOCOL_ERR_INTERNAL;
        }
        memset(props, 0, sizeof(xiot_props_t));
        val->p = props;
        props->prop_cnt = sub_cnt;

        if (sub_cnt > 0) {
            props->infos = (xiot_prop_info_t *)heap_caps_malloc(sub_cnt * sizeof(xiot_prop_info_t), MALLOC_CAP_SPIRAM);
            props->vals  = (xiot_prop_val_t *)heap_caps_malloc(sub_cnt * sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
            if (!props->infos || !props->vals) {
                if (props->infos) free(props->infos);
                if (props->vals)  free(props->vals);
                free(props);
                val->p = NULL;
                return UART_PROTOCOL_ERR_INTERNAL;
            }
            memset(props->infos, 0, sub_cnt * sizeof(xiot_prop_info_t));
            memset(props->vals, 0, sub_cnt * sizeof(xiot_prop_val_t));
        }

        for (uint8_t i = 0; i < sub_cnt; i++) {
            /* 子项头：piid(4字节 BE) + type(1字节)，先校验边界防止越界读 */
            if (comb_offset + 5 > remain) {
                *used_len = comb_offset;
                property_value_release(val); /* 释放 props + 已解析的子值，并置 val->p=NULL */
                return UART_PROTOCOL_ERR_INTERNAL;
            }
            /* 子项 piid（4字节 BE） */
            props->infos[i].did  = global_get_did();
            props->infos[i].piid = READ_U32_BE(&payload[comb_offset]);
            comb_offset += 4;

            /* 子项 type（1字节） */
            uint8_t sub_type = payload[comb_offset++];

            /* 递归解析子值（此时 comb_offset <= remain，相减不会下溢） */
            uint16_t sub_used = 0;
            if (property_value_set_impl(sub_type, &payload[comb_offset], remain - comb_offset, &props->vals[i], &sub_used, depth + 1) != 0) {
                *used_len = comb_offset;
                property_value_release(val);
                return UART_PROTOCOL_ERR_INTERNAL;
            }
            comb_offset += sub_used;
        }

        *used_len = comb_offset;
        break;
    }
    default:
        return UART_PROTOCOL_ERR_INTERNAL;
    }
    return 0;
}

<<<<<<< HEAD
static int property_value_set(uint8_t type, uint8_t *payload, uint16_t remain, xiot_prop_val_t *val, uint16_t *used_len)
{
    return property_value_set_impl(type, payload, remain, val, used_len, 0);
}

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

=======
>>>>>>> v1.6.0
void protocol_prop_change_speaker_vol(uint8_t vol)
{
    if (!joyinside_iot_cloud_is_connected() || !global_get_did()) {
        return;
    }
    xiot_prop_info_t info = {0x00};
    xiot_prop_val_t val = {0x00};

    info.did = global_get_did();
    info.siid = AC_SRV_SPEAKER;
    info.piid = AC_PIID_VOLUNE;
    val.type = XIOT_PROPERTY_TYPE_UINT8;
    val.u = vol;

    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_report = xiot_property_change_message_create(ids, &info, &val, 1);
    xcp_client_send(get_xcp_client_ctx(), prop_report);
    char *json = cJSON_PrintUnformatted(prop_report);
    if (json) {
        joyinside_log_debug("protocol_prop_change: %s", json);
        cJSON_free(json);
    }
    cJSON_Delete(prop_report);
    return;
}

void protocol_prop_change_speaker_enable(int enable)
{
    if (!joyinside_iot_cloud_is_connected() || !global_get_did()) {
        return;
    }
    xiot_prop_info_t info = {0x00};
    xiot_prop_val_t val = {0x00};

    info.did = global_get_did();
    info.siid = AC_SRV_SPEAKER;
    info.piid = AC_PIID_AUDIO_ENABLE;
    val.type = XIOT_PROPERTY_TYPE_BOOL;
    val.u = enable?1:0;

    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_report = xiot_property_change_message_create(ids, &info, &val, 1);
    xcp_client_send(get_xcp_client_ctx(), prop_report);
    char *json = cJSON_PrintUnformatted(prop_report);
    if (json) {
        joyinside_log_debug("protocol_prop_change: %s", json);
        cJSON_free(json);
    }
    cJSON_Delete(prop_report);
    return;
}

void protocol_prop_change_rsp(uint8_t result)
{
    uint8_t payload[1] = {0x00};
    payload[0] = result;
    uart_protocol_raw_send(PROTOCOL_CMD_PROP_CHANGE_REPORT_RSP, payload, 1);
}

void protocol_prop_change(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    if (!joyinside_iot_cloud_is_connected() || !global_get_did()) {
        protocol_prop_change_rsp(UART_SPEC_RESULT_CODE_FAILED);
        return;
    }

    if (!payload || payload_len < 1) {
        protocol_prop_change_rsp(UART_SPEC_RESULT_CODE_UNKNOWN_ERR);
        return;
    }

    uint16_t offset = 0;
    uint8_t count = payload[offset++];
    if (count == 0) {
        joyinside_log_err("protocol_prop_change failed, INVALID PARAMETER VALUE; count = %d", count);
        protocol_prop_change_rsp(UART_SPEC_RESULT_CODE_UNKNOWN_ERR);
        return;
    }

    xiot_prop_info_t *infos = heap_caps_malloc(count * sizeof(xiot_prop_info_t), MALLOC_CAP_SPIRAM);
    if (!infos) {
        protocol_prop_change_rsp(UART_SPEC_RESULT_CODE_UNKNOWN_ERR);
        joyinside_log_err("OOM at alloc infos mem in prop change.");
        return;
    }
    memset(infos, 0, count * sizeof(xiot_prop_info_t));
    xiot_prop_val_t *vals = heap_caps_malloc(count * sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
    if (!vals) {
        protocol_prop_change_rsp(UART_SPEC_RESULT_CODE_UNKNOWN_ERR);
        joyinside_log_err("OOM at alloc vals mem in prop change.");
        heap_caps_free(infos);
        return;
    }
    memset(vals, 0, count * sizeof(xiot_prop_val_t));

    uint8_t parsed = 0;
    for (uint8_t i = 0; i < count; i++) {
        if (offset + 9 > payload_len) {
            joyinside_log_err("payload truncated at prop %u", i);
            break;
        }
        infos[i].did = global_get_did();
        infos[i].siid = READ_U32_BE(&payload[offset]);
        offset += 4;
        infos[i].piid = READ_U32_BE(&payload[offset]);
        offset += 4;

        uint8_t type = payload[offset++];

        uint16_t used_len = 0;
        if (property_value_set(type, &payload[offset], payload_len - offset, &vals[i], &used_len) != 0) {
            joyinside_log_err("parse value failed at prop %u", i);
            break;
        }
        offset += used_len;
        parsed++;
    }

    uint8_t result = UART_SPEC_RESULT_CODE_SUCCESS;
    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_report = xiot_property_change_message_create(ids, infos, vals, parsed);
    if (prop_report) {
        if (xcp_client_send(get_xcp_client_ctx(), prop_report) == -1) {
            result = UART_SPEC_RESULT_CODE_UNKNOWN_ERR;
        }
        char *json = cJSON_PrintUnformatted(prop_report);
        if (json) {
            joyinside_log_debug("protocol_prop_change: %s", json);
            cJSON_free(json);
        }
        cJSON_Delete(prop_report);
    } else {
        result = UART_SPEC_RESULT_CODE_UNKNOWN_ERR;
    }

    for (int i = 0; i < parsed; i++) {
        property_value_release(&vals[i]);
    }
    heap_caps_free(infos);
    heap_caps_free(vals);
    

    protocol_prop_change_rsp(result);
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
    if (!joyinside_iot_cloud_is_connected() || !global_get_did()) {
         protocol_event_notify_rsp(UART_SPEC_RESULT_CODE_FAILED);
        return;
    }

    if (!payload || payload_len < 9) {   /* siid(4) + eiid(4) + count(1) */
        protocol_event_notify_rsp(UART_SPEC_RESULT_CODE_UNKNOWN_ERR);
        return;
    }

    xiot_prop_arg_t *arg = NULL;

    uint16_t offset = 0;
    uint32_t siid = READ_U32_BE(&payload[offset]);
    offset += 4;

    uint32_t eiid = READ_U32_BE(&payload[offset]);
    offset += 4;
    uint8_t count = payload[offset++];
    if (count != 0) {
        arg = heap_caps_malloc(count * sizeof(xiot_prop_arg_t), MALLOC_CAP_SPIRAM);
        if (!arg) {
            joyinside_log_err("event notify heap_caps_malloc mem failed");
            protocol_event_notify_rsp(UART_SPEC_RESULT_CODE_UNKNOWN_ERR);
            return;
        }
        memset(arg, 0, count * sizeof(xiot_prop_arg_t));
    }
    
    uint8_t parsed = 0;
    for (int i = 0; i < count; i++) {
        if (offset + 5 > payload_len) {   /* piid(4) + type(1) */
            joyinside_log_err("event notify payload truncated at arg %d", i);
            break;
        }
        (arg + i)->info.piid = READ_U32_BE(&payload[offset]);
        offset += 4;
        uint8_t type = payload[offset++];
        uint16_t used_len = 0;
        (arg + i)->vals = heap_caps_malloc(1 * sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
        if (!(arg + i)->vals) {
            joyinside_log_err("event notify vals alloc failed at arg %d", i);
            break;
        }
        memset((arg + i)->vals, 0, sizeof(xiot_prop_val_t));
        (arg + i)->val_cnt = 1;
        if (property_value_set(type, &payload[offset], payload_len - offset, (arg + i)->vals, &used_len) != 0) {
            joyinside_log_err("event notify parse value failed at arg %d", i);
            break;
        }
        offset += used_len;
        parsed++;
    }

    uint8_t result = UART_SPEC_RESULT_CODE_SUCCESS;
    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *event_report = xiot_event_occurred_message_create(ids, global_get_did(), siid, eiid, arg, parsed);
    if (event_report) {
        if (xcp_client_send(get_xcp_client_ctx(), event_report) == -1) {
            result = UART_SPEC_RESULT_CODE_UNKNOWN_ERR;
        }
        cJSON_Delete(event_report);
    } else {
        result = UART_SPEC_RESULT_CODE_UNKNOWN_ERR;
    }

    for (int i = 0; i < count; i++) {
        xiot_prop_val_t *vals = arg[i].vals;
        if (vals) {
            for (int j = 0; j < arg[i].val_cnt; j++) {
                property_value_release(&vals[j]);
            }
            heap_caps_free(vals);
            arg[i].vals = NULL;
        }
    }
    if (arg) {
        heap_caps_free(arg);
    }

    protocol_event_notify_rsp(result);
}

void protocol_prop_notify_rsp(uint8_t result)
{
    uint8_t payload[1] = {0x00};
    payload[0] = result;
    //uart_protocol_send(PROTOCOL_CMD_PROP_NOTIFY_REPORT_RSP, 0, payload, 1, 0, NULL, NULL);
    uart_protocol_raw_send(PROTOCOL_CMD_PROP_NOTIFY_REPORT_RSP, payload, 1);
}

void protocol_prop_notify(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    if (!joyinside_iot_cloud_is_connected() || !global_get_did()) {
        protocol_prop_notify_rsp(UART_SPEC_RESULT_CODE_FAILED);
        return;
    }

    if (!payload || payload_len < 1) {
        protocol_prop_notify_rsp(UART_SPEC_RESULT_CODE_UNKNOWN_ERR);
        return;
    }

    uint8_t result = UART_SPEC_RESULT_CODE_SUCCESS;
    uint16_t offset = 0;
    uint8_t count = payload[offset++];
    if (count == 0) {
        joyinside_log_err("protocol_prop_notify failed, INVALID PARAMETER VALUE; count = %d", count);
        protocol_prop_notify_rsp(UART_SPEC_RESULT_CODE_UNKNOWN_ERR);
        return;
    }

    // printf("count = %u\n", count);
    
    xiot_prop_info_t *infos = heap_caps_malloc((count) * sizeof(xiot_prop_info_t) + (count) * sizeof(xiot_prop_val_t), 
                                                MALLOC_CAP_SPIRAM);
    if (!infos) {
        joyinside_log_err("OOM at protocol_prop_notify alloc %d", 
            (count) * sizeof(xiot_prop_info_t) + (count) * sizeof(xiot_prop_val_t));
        reset_req_notify_all_timeout(5*60, false);
        protocol_prop_notify_rsp(UART_SPEC_RESULT_CODE_UNKNOWN_ERR);
        return;
    }
    
    xiot_prop_val_t *vals = (xiot_prop_val_t *)(((uint8_t *)infos) + (count * sizeof(xiot_prop_info_t)));
    memset(infos, 0, count * sizeof(xiot_prop_info_t) + count * sizeof(xiot_prop_val_t));
    
    uint8_t parsed = 0;
    for (uint8_t i = 0; i < count; i++) {
        if (offset + 9 > payload_len) {
            joyinside_log_err("payload truncated at prop %u", i);
            break;
        }
        infos[i].did = global_get_did();
        infos[i].siid = READ_U32_BE(&payload[offset]);
        offset += 4;
        infos[i].piid = READ_U32_BE(&payload[offset]);
        offset += 4;

        uint8_t type = payload[offset++];

        uint16_t used_len = 0;
        if (property_value_set(type, &payload[offset], payload_len - offset, &vals[i], &used_len) != 0) {
            joyinside_log_err("parse value failed at prop %u", i);
            break;
        }
        offset += used_len;
        parsed++;
    }
    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_report = xiot_property_notify_message_create(ids, infos, vals, parsed);
    if (prop_report) {
        if (xcp_client_send(get_xcp_client_ctx(), prop_report) == -1) {
            result = UART_SPEC_RESULT_CODE_UNKNOWN_ERR;
            reset_req_notify_all_timeout(5*60, false); //notify failed, retry 5m
        } else {
            reset_req_notify_all_timeout(3*60*60, true); //notify success, retry 3hour
        }
        char *json = cJSON_PrintUnformatted(prop_report);
        if (json) {
            joyinside_log_debug("protocol_prop_notify: %s", json);
            cJSON_free(json);
        }
        cJSON_Delete(prop_report);
    } else {
        result = UART_SPEC_RESULT_CODE_UNKNOWN_ERR;
        reset_req_notify_all_timeout(5*60, false);
    }

    for (int i = 0; i < parsed; i++) {
        property_value_release(&vals[i]);
    }
    heap_caps_free(infos);
    protocol_prop_notify_rsp(result);
}



//

/**
 * @brief xiaxing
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

int read_result_generate(int8_t code, uint8_t type, uint8_t *payload, uint16_t remain, xiot_prop_result_t *result, uint16_t *used_len)
{
    if (!payload || !result || !used_len) {
        return -1;
    }
    *used_len = 0;
    if (code == 0) {
        int ret = property_value_set(type, payload, remain, &result->val, used_len);
        if (ret != 0) {
            result_code_parse(ret, result);
            return ret;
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
        joyinside_log_err("protocol_prop_read_rsp_cb: user_data is NULL");
        return;
    }

    protocol_result_t *p_result = (protocol_result_t *)user_data;

    uint16_t offset = 0; uint8_t i = 0;
    uint8_t count = (payload && payload_len >= 1) ? payload[offset++] : 0;

    for (i = 0; i < count; i++) {
        if (p_result->index >= p_result->cap) {
            joyinside_log_err("rsp count %u exceeds cap %d", count, p_result->cap);
            break;
        }
        if (offset + 10 > payload_len) {
            joyinside_log_err("rsp truncated");
            break;
        }

        int index = p_result->index++;
        xiot_prop_info_t *info = p_result->infos + index;
        xiot_prop_result_t *result = p_result->prop_result + index;

        info->did = global_get_did();
        info->siid = READ_U32_BE(&payload[offset]);
        offset += 4;
        info->piid = READ_U32_BE(&payload[offset]);
        offset += 4;
        
        int8_t code = (int8_t)payload[offset++];

        uint8_t type = payload[offset++];

        joyinside_log_debug(">>>> type = %d", type);
        
        uint16_t used_len = 0;
        int gret = read_result_generate(code, type, &payload[offset], payload_len - offset, result, &used_len);
        offset += used_len;
        if (gret != 0) {
            joyinside_log_err("read result parse failed, stop parsing further");
            break;
        }
    }

    cJSON *prop_result = xiot_property_read_result_iq_create(p_result->id, p_result->infos, p_result->prop_result, p_result->index);
    if (prop_result) {
        xcp_client_send(get_xcp_client_ctx(), prop_result);
        cJSON_Delete(prop_result);
    }
    protocol_result_release(p_result);

    return;
}

void protocol_prop_read(const char *id, xiot_query_read_prop_params_t *read_prop_params)
{
    if (!id || !read_prop_params) {
        joyinside_log_err("INVALID PARAMETER VALUE, id or read_prop_params is NULL");
        return;
    }
    int prop_cnt = read_prop_params->prop_cnt;

    protocol_result_t *p_result = heap_caps_malloc(sizeof(protocol_result_t) + \
                                                    prop_cnt * sizeof(xiot_prop_info_t) + \
                                                    prop_cnt * sizeof(xiot_prop_result_t),
                                                    MALLOC_CAP_SPIRAM);
    if (!p_result) {
        joyinside_log_err("OOM at alloc read properties result.");
        return;
    }
    memset(p_result, 0x00, sizeof(protocol_result_t) + (prop_cnt * sizeof(xiot_prop_info_t)) + (prop_cnt * sizeof(xiot_prop_result_t)));
    p_result->id = id ? strdup(id) : NULL;
    if (!p_result->id) {
        joyinside_log_err("prop read: dup id failed");
        heap_caps_free(p_result);
        return;
    }
    p_result->index = 0;
    p_result->cap = prop_cnt;
    p_result->infos = (xiot_prop_info_t *)((uint8_t *)p_result + sizeof(protocol_result_t));
    p_result->prop_result = (xiot_prop_result_t *)((uint8_t *)p_result + sizeof(protocol_result_t) + prop_cnt * sizeof(xiot_prop_info_t) );
    p_result->result_type = SPEC_PROTOCOL_RESULT_PROP;

    uint8_t *payload = heap_caps_malloc(PROTOCOL_PAYLOAD_MAX_SIZE, MALLOC_CAP_SPIRAM);
    if (payload == NULL) {
        joyinside_log_err("protocol_prop_read: malloc failed");
        free(p_result->id);
        heap_caps_free(p_result);
        return;
    }
    memset(payload, 0, PROTOCOL_PAYLOAD_MAX_SIZE);

    int i;
    uint16_t offset = 0;
    uint16_t protocol_cnt = 0;
    offset += 1;
    for(i = 0; i < prop_cnt; i++) {
        xiot_prop_info_t *info = read_prop_params->info + i;
        switch (info->siid)
        {
        case AC_SRV_DEV_INFO: 
        {
            switch (info->piid)
            {
            case AC_PROP_FIRM:
                (p_result->infos + p_result->index)->did = global_get_did();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = 0;
                (p_result->prop_result + p_result->index)->description = "OK";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_STRING;
                (p_result->prop_result + p_result->index)->val.s = strdup(FIRM_VERSION);
                p_result->index ++;
                break;
            case AC_PROP_OEM:
                (p_result->infos + p_result->index)->did = global_get_did();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = 0;
                (p_result->prop_result + p_result->index)->description = "OK";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_STRING;
                (p_result->prop_result + p_result->index)->val.s = strdup(HW_OEM);
                p_result->index ++;
                break;
            case AC_PROP_HW_VERSION:
                (p_result->infos + p_result->index)->did = global_get_did();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = 0;
                (p_result->prop_result + p_result->index)->description = "OK";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_STRING;
                (p_result->prop_result + p_result->index)->val.s = strdup(HW_VERSION);
                p_result->index ++;
                break;
            default:
            {
                (p_result->infos + p_result->index)->did = global_get_did();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = -1;
                (p_result->prop_result + p_result->index)->description = "Not support this piid";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
                p_result->index ++;
            }break;
            }
        }break;
        case AC_SRV_SPEAKER:
        {
            switch(info->piid) {
            case AC_PIID_VOLUNE:
                (p_result->infos + p_result->index)->did = global_get_did();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = 0;
                (p_result->prop_result + p_result->index)->description = "OK";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_UINT8;
                //esp_audio_get_play_vol((int *)&((p_result->prop_result + p_result->index)->val.i)); 
                board_get_output_volume((int *)&((p_result->prop_result + p_result->index)->val.i));
                p_result->index ++;
                break;
            case AC_PIID_AUDIO_ENABLE:
                (p_result->infos + p_result->index)->did = global_get_did();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = 0;
                (p_result->prop_result + p_result->index)->description = "OK";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_BOOL;
                (p_result->prop_result + p_result->index)->val.u = board_is_enable()?1:0;
                p_result->index ++;
                break;
            default:
            {
                (p_result->infos + p_result->index)->did = global_get_did();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = -1;
                (p_result->prop_result + p_result->index)->description = "Not support this piid";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
                p_result->index ++;
            }break;
            }
        }break;
        case AC_SRV_WIFI_CONNECTIVITY:
        {
            switch (info->piid)
            {
            case AC_PIID_IPV4_ADDR:
            {
                char *ip = wifi_manager_get_ip();
                (p_result->infos + p_result->index)->did = global_get_did();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = 0;
                (p_result->prop_result + p_result->index)->description = "OK";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_STRING;
                (p_result->prop_result + p_result->index)->val.s = ip?strdup(ip):NULL;
                p_result->index ++;
            }break;
            case AC_PIID_IPV4_SUBNET_MASK:
            {
                char *mask = wifi_manager_get_mask();
                (p_result->infos + p_result->index)->did = global_get_did();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = 0;
                (p_result->prop_result + p_result->index)->description = "OK";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_STRING;
                (p_result->prop_result + p_result->index)->val.s = mask?strdup(mask):NULL;
                p_result->index ++;
            }break;
            case AC_PIID_MAC_ADDR:
            {
                char *mac = wifi_manager_get_mac();
                (p_result->infos + p_result->index)->did = global_get_did();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = 0;
                (p_result->prop_result + p_result->index)->description = "OK";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_STRING;
                (p_result->prop_result + p_result->index)->val.s = mac?strdup(mac):NULL;
                p_result->index ++;
            }break;
            case AC_PIID_RSSI:
            {
                (p_result->infos + p_result->index)->did = global_get_did();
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
                (p_result->infos + p_result->index)->did = global_get_did();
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
            (p_result->infos + p_result->index)->did = global_get_did();
            (p_result->infos + p_result->index)->siid = info->siid;
            (p_result->infos + p_result->index)->piid = info->piid;
            timer_prop_read(id, info->siid, info->piid, (p_result->prop_result + p_result->index));
            p_result->index ++;
        }break;
        default:
            //Set default value
            if (offset + 8 >= PROTOCOL_PAYLOAD_MAX_SIZE) {
                joyinside_log_err("prop read payload full, report err siid=%u piid=%u", info->siid, info->piid);
                if (p_result->index < p_result->cap) {
                    (p_result->infos + p_result->index)->did = global_get_did();
                    (p_result->infos + p_result->index)->siid = info->siid;
                    (p_result->infos + p_result->index)->piid = info->piid;
                    (p_result->prop_result + p_result->index)->status = -1;
                    (p_result->prop_result + p_result->index)->description = "Too many properties";
                    (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
                    p_result->index ++;
                }
                break;
            }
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
                if (info->siid == AC_SRV_DEV_INFO || info->siid == AC_SRV_OTA || info->siid == AC_SRV_WIFI_CONNECTIVITY ||
                    info->siid == AC_SRV_SPEAKER || info->siid == XIOT_SRV_TIMER) {
                        continue;
                    }
                if (p_result->index >= p_result->cap) {
                    break;
                }
                (p_result->infos + p_result->index)->did = global_get_did();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = -7;
                (p_result->prop_result + p_result->index)->description = "Busy";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
                p_result->index ++;
            }
            cJSON *prop_result = xiot_property_read_result_iq_create(p_result->id, p_result->infos, p_result->prop_result, p_result->index);
            if (prop_result) {
                xcp_client_send(get_xcp_client_ctx(), prop_result);
                cJSON_Delete(prop_result);
            }
            protocol_result_release(p_result);
        }
    } else {
        cJSON *prop_result = xiot_property_read_result_iq_create(p_result->id, p_result->infos, p_result->prop_result, p_result->index);
        if (prop_result) {
            xcp_client_send(get_xcp_client_ctx(), prop_result);
            cJSON_Delete(prop_result);
        }
        protocol_result_release(p_result);
    }
    heap_caps_free(payload);
    return;
}

static int16_t value_to_protocol_impl(xiot_prop_val_t *val, uint8_t *payload, uint16_t cap, int depth)
{
    uint16_t offset = 0;
    if (!val || !payload) return 0;
    switch (val->type) {
    case XIOT_PROPERTY_TYPE_BOOL:
        if (cap < 2) return 0;
        payload[offset++] = UART_XIOT_FORMAT_BOOL;
        payload[offset++] = val->u ? 1 : 0;
        break;
    case XIOT_PROPERTY_TYPE_UINT8:
        if (cap < 2) return 0;
        payload[offset++] = UART_XIOT_FORMAT_UINT8;
        payload[offset++] = (uint8_t)val->u;
        break;
    case XIOT_PROPERTY_TYPE_UINT16:
        if (cap < 3) return 0;
        payload[offset++] = UART_XIOT_FORMAT_UINT16;
        PAYLOAD_SET_UINT16(payload, offset, (uint16_t)val->u);
        break;
    case XIOT_PROPERTY_TYPE_UINT32:
        if (cap < 5) return 0;
        payload[offset++] = UART_XIOT_FORMAT_UINT32;
        PAYLOAD_SET_UINT32(payload, offset, (uint32_t)val->u);
        break;
    case XIOT_PROPERTY_TYPE_INT8:
        if (cap < 2) return 0;
        payload[offset++] = UART_XIOT_FORMAT_INT8;
        payload[offset++] = (int8_t)val->i;
        break;
    case XIOT_PROPERTY_TYPE_INT16:
        if (cap < 3) return 0;
        payload[offset++] = UART_XIOT_FORMAT_INT16;
        PAYLOAD_SET_I16(payload, offset, (int16_t)val->i);
        break;
    case XIOT_PROPERTY_TYPE_INT32:
        if (cap < 5) return 0;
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
        if (cap < 10) return 0;   /* type(1) + bit(1) + 8字节数值 */
        payload[offset++] = UART_XIOT_FORMAT_NUMBER;
        payload[offset++] = 6;
        int64_t __value = (int64_t)(val->f * 1000000);
        PAYLOAD_SET_I32(payload, offset, (int32_t)(__value >> 32));
        PAYLOAD_SET_I32(payload, offset, (int32_t)__value);
        //PAYLOAD_SET_DOUBLE(payload, offset, val->f);
        //joyinside_log_debug("Number value: %f, %ld", val->f, val->i64);
        //joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, &payload[offset-8], 8);
        break;
    case XIOT_PROPERTY_TYPE_STRING: {
        const char *s = val->s ? val->s : "";
        size_t slen = strlen(s);
        if (slen > 255) {
            joyinside_log_debug("slen is too long, truncated");
            slen = 255;
        }
        if (cap < (uint16_t)(2 + slen)) return 0;
        payload[offset++] = UART_XIOT_FORMAT_STRING;
        payload[offset++] = (uint8_t)slen;
        memcpy(&payload[offset], s, slen);
        offset += slen;
        break;
    }
    case XIOT_PROPERTY_TYPE_COMBINATION: {
        if (depth > PROP_VALUE_MAX_COMB_DEPTH) return 0; /* 组合类型嵌套超限 */
        if (cap < 2) return 0;   /* type(1) + 子项数量(1) */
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
            if (offset + 4 > cap) return 0;
            PAYLOAD_SET_UINT32(payload, offset, props->infos[i].piid);
            uint16_t sub = value_to_protocol_impl(&props->vals[i], &payload[offset], cap - offset, depth + 1);
            if (sub == 0) return 0;
            offset += sub;
        }
        break;
    }
    default:
        return 0;
    }
    return offset;
}

int16_t value_to_protocol(xiot_prop_val_t *val, uint8_t *payload, uint16_t cap)
{
    return value_to_protocol_impl(val, payload, cap, 0);
}

void protocol_prop_write_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    if (user_data == NULL) {
        joyinside_log_err("user_data(protocol_result_t) is NULL");
        return;
    }

    protocol_result_t *p_result = (protocol_result_t *)user_data;

    uint16_t offset = 0;
    uint8_t count = (payload && payload_len >= 1) ? payload[offset++] : 0;
    for (uint8_t i = 0; i < count; i++) {
        if (p_result->index >= p_result->cap) {
            joyinside_log_err("rsp count %u exceeds cap %d", count, p_result->cap);
            break;
        }
        if (offset + 9 > payload_len) {
            joyinside_log_err("rsp truncated");
            break;
        }

        int index = p_result->index;
        xiot_prop_info_t *info = p_result->infos + index;
        xiot_prop_result_t *result = p_result->prop_result + index;
        info->did = global_get_did();
        info->siid = READ_U32_BE(&payload[offset]);
        offset += 4;
        info->piid = READ_U32_BE(&payload[offset]);
        offset += 4;

        int err_code = (int8_t)payload[offset++];
        result_code_parse(err_code, result);
        p_result->index += 1;
    }

    cJSON *write_result = xiot_property_write_result_iq_create(p_result->id, p_result->infos, p_result->prop_result, p_result->index);
    if (write_result) {
        xcp_client_send(get_xcp_client_ctx(), write_result);

        cJSON_Delete(write_result);
    }

    protocol_result_release(p_result);
}

void protocol_prop_write(const char *id, xiot_query_write_prop_params_t *write_prop_params)
{
    if (!id || !write_prop_params) {
        joyinside_log_err("INVALID PARAMETER VALUE, id or write_prop_params is NULL");
        return;
    }
    int prop_cnt = write_prop_params->prop_cnt, i;

    protocol_result_t *p_result = heap_caps_malloc(sizeof(protocol_result_t) + 
                                                    (prop_cnt * sizeof(xiot_prop_info_t)) +
                                                    (prop_cnt * sizeof(xiot_prop_result_t)), 
                                                MALLOC_CAP_SPIRAM);
    if (!p_result) {
        joyinside_log_err("OOM at alloc spec_protocol result int propties_write.");
        return;
    }
    memset(p_result, 0x00, sizeof(protocol_result_t) + (prop_cnt * sizeof(xiot_prop_info_t)) + (prop_cnt * sizeof(xiot_prop_result_t)));
    p_result->id = strdup(id);
    if (!p_result->id) {
        joyinside_log_err("prop write: dup id failed");
        heap_caps_free(p_result);
        return;
    }
    p_result->index = 0;
    p_result->cap = prop_cnt;
    p_result->infos = (xiot_prop_info_t *)(((uint8_t *)p_result) + sizeof(protocol_result_t));
    p_result->prop_result = (xiot_prop_result_t *)(((uint8_t *)p_result) + sizeof(protocol_result_t) + prop_cnt * sizeof(xiot_prop_info_t));
    p_result->result_type = SPEC_PROTOCOL_RESULT_PROP;

    uint8_t *payload = heap_caps_malloc(PROTOCOL_PAYLOAD_MAX_SIZE, MALLOC_CAP_SPIRAM);
    if (payload == NULL) {
        joyinside_log_err("heap_caps_malloc failed");
        free(p_result->id);
        heap_caps_free(p_result);
        return;
    }
    memset(payload, 0, PROTOCOL_PAYLOAD_MAX_SIZE);

    uint16_t offset = 0;
    uint16_t protocol_cnt = 0;
    offset += 1;
    for (i = 0; i < prop_cnt; i++) {
        xiot_prop_info_t *info = write_prop_params->info + i;
        xiot_prop_val_t *val = write_prop_params->vals + i;
        /* 模组端处理 */
        if (info->siid == AC_SRV_SPEAKER) {
            p_result->infos[p_result->index].did = global_get_did();
            p_result->infos[p_result->index].siid = info->siid;
            p_result->infos[p_result->index].piid = info->piid;
            p_result->prop_result[p_result->index].status = 0;
            p_result->prop_result[p_result->index].description = "OK";
            p_result->index += 1;
            
            if (info->piid == AC_PIID_VOLUNE) {
                uint8_t volume = (uint8_t)prop_val_to_int(val);
                joyinside_log_debug(">>>>Set vol: %d", volume);
                joyinside_set_vol(volume);
                protocol_write_vol_change_notify();
                protocol_prop_change_speaker_vol(volume);
            } else if (info->piid == AC_PIID_AUDIO_ENABLE) {
                bool enable = (prop_val_to_int(val) != 0);
                if (enable != get_audio_enable()) {
                    audio_enable(enable);
                    protocol_write_audio_enable_notify(enable);
                    protocol_prop_change_speaker_enable(enable?1:0);
                }
            }
        } else if (info->siid == XIOT_SRV_TIMER) {
            p_result->infos[p_result->index].did = global_get_did();
            p_result->infos[p_result->index].siid = info->siid;
            p_result->infos[p_result->index].piid = info->piid;
            p_result->prop_result[p_result->index].status = 0;
            p_result->prop_result[p_result->index].description = "OK";

            device_timer_write(id, info->siid, info->piid, val, (p_result->prop_result + p_result->index));
            p_result->index += 1;
        } else {
            /* MCU端处理 */
            if (offset + 8 >= PROTOCOL_PAYLOAD_MAX_SIZE) {
                joyinside_log_err("prop write payload full, report err siid=%u piid=%u", info->siid, info->piid);
                if (p_result->index < p_result->cap) {
                    p_result->infos[p_result->index].did = global_get_did();
                    p_result->infos[p_result->index].siid = info->siid;
                    p_result->infos[p_result->index].piid = info->piid;
                    p_result->prop_result[p_result->index].status = -1;
                    p_result->prop_result[p_result->index].description = "Too many properties";
                    p_result->prop_result[p_result->index].val.type = XIOT_PROPERTY_TYPE_UNKOWN;
                    p_result->index += 1;
                }
                continue;
            }
            uint16_t hdr = offset;
            PAYLOAD_SET_UINT32(payload, offset, info->siid);
            PAYLOAD_SET_UINT32(payload, offset, info->piid);
            uint16_t vlen = value_to_protocol(val, &payload[offset], PROTOCOL_PAYLOAD_MAX_SIZE - offset);
            if (vlen == 0) {
                joyinside_log_err("prop write value not written (full/unsupported)");
                offset = hdr;
                continue;
            }
            offset += vlen;
            protocol_cnt++;
        }
    }

    if (protocol_cnt > 0) { //有一部分需要MCU处理，所以需要等MCU的回复后，再发送
        payload[0] = protocol_cnt;
        if (!uart_protocol_send(PROTOCOL_CMD_METHOD_WEITE, PROTOCOL_CMD_METHOD_WRITE_RSP, 
                payload, offset, PROTOCOL_PROP_WRITE_RESULT_TIMEOUT, protocol_prop_write_rsp_cb, (void *)p_result)) {
            for ( i = 0; i < prop_cnt; i++) {
                xiot_prop_info_t *info = write_prop_params->info + i;
                if (info->siid == AC_SRV_DEV_INFO || info->siid == AC_SRV_OTA || info->siid == AC_SRV_WIFI_CONNECTIVITY ||
                    info->siid == AC_SRV_SPEAKER || info->siid == XIOT_SRV_TIMER) {
                        continue;
                    }
                if (p_result->index >= p_result->cap) {
                    break;
                }
                (p_result->infos + p_result->index)->did = global_get_did();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = -7;
                (p_result->prop_result + p_result->index)->description = "Busy";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
                p_result->index ++;
            }
            cJSON *write_result = xiot_property_write_result_iq_create(p_result->id, p_result->infos,
                                                                        p_result->prop_result, p_result->index);
            if (write_result) {
                xcp_client_send(get_xcp_client_ctx(), write_result);
                cJSON_Delete(write_result);
            }
            protocol_result_release(p_result);
            p_result = NULL;
        }
    } else {
        //全部由模组处理的数据，直接由模组返回
        cJSON *write_result = xiot_property_write_result_iq_create(p_result->id, p_result->infos, p_result->prop_result, p_result->index);
        if (write_result) {
            xcp_client_send(get_xcp_client_ctx(), write_result);
            cJSON_Delete(write_result);
        }
        protocol_result_release(p_result);
        p_result = NULL;
    }
    heap_caps_free(payload);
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

void protocol_invoke_action_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    if (user_data == NULL) {
        joyinside_log_err("user_data(msg_id) is NULL");
        return ;
    }

    if (!payload || payload_len < 10) {   /* siid(4) + aiid(4) + code(1) + arg_cnt(1) */
        joyinside_log_err("invoke action rsp truncated");
        return;
    }

    protocol_result_t *p_result = (protocol_result_t *)user_data;
    char *ids = p_result->id;

    uint16_t offset = 0;

    xiot_action_result_t results = {0};
    results.action.info.did = global_get_did();
    results.action.info.siid = READ_U32_BE(&payload[offset]);
    offset += 4;
    results.action.info.aiid = READ_U32_BE(&payload[offset]);
    offset += 4;
    int8_t code = (int8_t)payload[offset++];
    action_result_code_parse(code, &results);
    joyinside_log_debug("code:%d", code);
    results.action.arg_cnt = payload[offset++];
    if (results.action.arg_cnt == 0) {
        results.action.args = NULL;
    } else {
        results.action.args = heap_caps_malloc(results.action.arg_cnt * sizeof(xiot_prop_arg_t), MALLOC_CAP_SPIRAM);
        if (results.action.args == NULL) {
            joyinside_log_err("heap_caps_malloc failed");
            results.action.arg_cnt = 0;
        } else {
            memset(results.action.args, 0, results.action.arg_cnt * sizeof(xiot_prop_arg_t));
            for (int i = 0; i < results.action.arg_cnt; i++) {
                if (offset + 5 > payload_len) {   /* piid(4) + type(1) */
                    joyinside_log_err("rsp truncated");
                    results.action.arg_cnt = i;
                    break;
                }

                results.action.args[i].info.piid = READ_U32_BE(&payload[offset]);
                offset += 4;
                uint8_t type = payload[offset++];
                uint16_t used_len = 0;
                results.action.args[i].vals = heap_caps_malloc(sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
                if (!results.action.args[i].vals) {
                    joyinside_log_err("rsp vals alloc failed");
                    results.action.arg_cnt = i;
                    break;
                }
                memset(results.action.args[i].vals, 0, sizeof(xiot_prop_val_t));
                results.action.args[i].val_cnt = 1;
                if (property_value_set(type, &payload[offset], payload_len - offset, &results.action.args[i].vals[0], &used_len) != 0) {
                    joyinside_log_err("rsp parse value failed at arg %d", i);
                    results.action.arg_cnt = i;
                    break;
                }
                offset += used_len;
            }
        }
    }

    cJSON *action_result = xiot_action_result_iq_create(ids, &results, 1);
    if (action_result) {
        xcp_client_send(get_xcp_client_ctx(), action_result);
        cJSON_Delete(action_result);
    }
    xiot_action_result_release(&results);
    protocol_result_release(p_result);
}

void protocol_invoke_action(const char *id, xiot_query_action_params_t *action_in)
{
    // int action_cnt = (uint8_t)action_in->action_cnt;
    if (!id || !action_in || action_in->action_cnt < 1 || !action_in->actions) {
        joyinside_log_err("invoke action: invalid params");
        return;
    }

    protocol_result_t *p_result = heap_caps_malloc(sizeof(protocol_result_t), MALLOC_CAP_SPIRAM);
    if (!p_result) {
        joyinside_log_err("OOM at alloc spec_protocol result int invoke action.");
        return;
    }
    p_result->id = id ? strdup(id) : NULL;
    if (!p_result->id) {
        joyinside_log_err("invoke action: dup id failed");
        heap_caps_free(p_result);
        return;
    }
    p_result->index = 0;
    p_result->cap = action_in->actions[0].arg_cnt;
    p_result->infos = NULL;
    p_result->action_result = NULL;
    p_result->result_type = SPEC_PROTOCOL_RESULT_ACTION;

    uint8_t *payload = heap_caps_malloc(PROTOCOL_PAYLOAD_MAX_SIZE, MALLOC_CAP_SPIRAM);
    if (payload == NULL) {
        joyinside_log_err("heap_caps_malloc failed");
        free(p_result->id);
        heap_caps_free(p_result);
        return;
    }
    memset(payload, 0, PROTOCOL_PAYLOAD_MAX_SIZE);

    uint16_t offset = 0;
    PAYLOAD_SET_UINT32(payload, offset, action_in->actions[0].info.siid);
    PAYLOAD_SET_UINT32(payload, offset, action_in->actions[0].info.aiid);
    int prop_cnt = action_in->actions[0].arg_cnt;
    if (prop_cnt > 0 && !action_in->actions[0].args) {
        joyinside_log_err("invoke action: arg_cnt %d but args is NULL", prop_cnt);
        prop_cnt = 0;
    }
    uint16_t cnt_pos = offset;
    payload[offset++] = (uint8_t)prop_cnt;
    uint8_t written_cnt = 0;
    for (int i = 0; i < prop_cnt; i++) {
        if (offset + 4 >= PROTOCOL_PAYLOAD_MAX_SIZE) {
            joyinside_log_err("invoke action payload full, drop remaining args");
            break;
        }
        uint16_t hdr = offset;
        PAYLOAD_SET_UINT32(payload, offset, action_in->actions[0].args[i].info.piid);
        if (!action_in->actions[0].args[i].vals) {
            joyinside_log_err("invoke action arg %d vals is NULL", i);
            offset = hdr;
            continue;
        }
        uint16_t vlen = value_to_protocol(action_in->actions[0].args[i].vals, &payload[offset], PROTOCOL_PAYLOAD_MAX_SIZE - offset);
        if (vlen == 0) {
            joyinside_log_err("invoke action arg value not written (full/unsupported)");
            offset = hdr;
            continue;
        }
        offset += vlen;
        written_cnt++;
    }
    payload[cnt_pos] = written_cnt;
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
        if (action_result) {
            xcp_client_send(get_xcp_client_ctx(), action_result);
            cJSON_Delete(action_result);
        }
        xiot_action_result_release(&results);
        protocol_result_release(p_result);
        p_result = NULL;

    }
    heap_caps_free(payload);
}

void protocol_req_notify_all()
{
    //uart_protocol_send(PROTOCOL_CMD_REQ_PROP_NOTIFY_ALL, 0, NULL, 0, 0, NULL, NULL);
    uart_protocol_raw_send(PROTOCOL_CMD_REQ_PROP_NOTIFY_ALL, NULL, 0);
}

void protocol_req_notify_all_resp_cb(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    if (payload && payload_len >= 1) {
        joyinside_log_debug("Notify all uart resp result: %02x", payload[0]);
    }
    reset_req_notify_all_timeout(5*60, false);    //15m req next
}




