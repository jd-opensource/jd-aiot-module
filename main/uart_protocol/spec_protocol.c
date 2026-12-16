/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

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

#include "joyinside_global.h"
#include "module_spec.h"
#include "voiceprint.h"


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
extern void audio_enable_set(bool enable);
extern bool audio_enable_get();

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

static int property_value_set_impl(uint8_t type, uint8_t *payload, uint16_t remain,
                                   xiot_prop_val_t *val, uint8_t val_cnt,
                                   uint16_t *used_len, int depth)
{
    if (!payload || !val || !used_len || val_cnt < 1) {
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
        break;
    case UART_XIOT_FORMAT_ARRAY: {
        if (remain < 2) return UART_PROTOCOL_ERR_INTERNAL;
        uint8_t count = payload[0];
        uint8_t array_type = payload[1];
        if (array_type == UART_XIOT_FORMAT_ARRAY) return UART_PROTOCOL_ERR_INTERNAL;
        if (count < 1 || count > val_cnt || count > remain - 2) return UART_PROTOCOL_ERR_INTERNAL;

        uint16_t arr_offset = 2;    /* 跳过 元素数量 + 元素类型 头部 */
        for (uint8_t i = 0; i < count; i++) {
            uint16_t sub_used = 0;
            if (property_value_set_impl(array_type, &payload[arr_offset], remain - arr_offset,
                                        &val[i], 1, &sub_used, depth) != 0) {
                *used_len = arr_offset;
                for (uint8_t k = 0; k < i; k++) {
                    property_value_release(&val[k]);
                }
                return UART_PROTOCOL_ERR_INTERNAL;
            }
            arr_offset += sub_used;
        }

        *used_len = arr_offset;
        break;
    }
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
            props->infos[i].did  = did_get()?did_get():"@@@@@@@@";
            props->infos[i].piid = READ_U32_BE(&payload[comb_offset]);
            comb_offset += 4;

            /* 子项 type（1字节） */
            uint8_t sub_type = payload[comb_offset++];

            /* 递归解析子值（此时 comb_offset <= remain，相减不会下溢）；组合子项为单值槽位 */
            uint16_t sub_used = 0;
            if (property_value_set_impl(sub_type, &payload[comb_offset], remain - comb_offset, &props->vals[i], 1, &sub_used, depth + 1) != 0) {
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

static int property_value_set(uint8_t type, uint8_t *payload, uint16_t remain, xiot_prop_val_t *val, uint16_t *used_len)
{
    return property_value_set_impl(type, payload, remain, val, 1, used_len, 0);
}

static int property_values_set(uint8_t type, uint8_t *payload, uint16_t remain,
                               xiot_prop_val_t **out_vals, int *out_val_cnt, uint16_t *used_len)
{
    if (!payload || !out_vals || !out_val_cnt || !used_len) {
        return UART_PROTOCOL_ERR_INTERNAL;
    }
    *out_vals = NULL;
    *out_val_cnt = 0;
    *used_len = 0;

    uint8_t val_cnt = 1;
    if (type == UART_XIOT_FORMAT_ARRAY) {
        if (remain < 2) return UART_PROTOCOL_ERR_INTERNAL;
        val_cnt = payload[0];
        if (payload[1] == UART_XIOT_FORMAT_ARRAY) return UART_PROTOCOL_ERR_INTERNAL; /* 数组元素不允许再为数组 */
        if (val_cnt < 1 || val_cnt > remain - 2) return UART_PROTOCOL_ERR_INTERNAL;
    }

    xiot_prop_val_t *vals = heap_caps_malloc(val_cnt * sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
    if (!vals) return UART_PROTOCOL_ERR_INTERNAL;
    memset(vals, 0, val_cnt * sizeof(xiot_prop_val_t));

    if (property_value_set_impl(type, payload, remain, vals, val_cnt, used_len, 0) != 0) {
        heap_caps_free(vals);
        return UART_PROTOCOL_ERR_INTERNAL;
    }

    *out_vals = vals;
    *out_val_cnt = val_cnt;
    return 0;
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

void protocol_prop_change_rsp(uint8_t result)
{
    uint8_t payload[1] = {0x00};
    payload[0] = result;
    uart_protocol_raw_send(PROTOCOL_CMD_PROP_CHANGE_REPORT_RSP, payload, 1);
}

void protocol_prop_change(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    if (!joyinside_iot_cloud_is_connected() || !did_get()) {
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
        infos[i].did = did_get()?did_get():"@@@@@@@@";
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
    if (!joyinside_iot_cloud_is_connected() || !did_get()) {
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
        xiot_prop_val_t *vals = NULL;
        int val_cnt = 0;
        if (property_values_set(type, &payload[offset], payload_len - offset, &vals, &val_cnt, &used_len) != 0) {
            joyinside_log_err("event notify parse value failed at arg %d", i);
            break;
        }
        (arg + i)->vals = vals;
        (arg + i)->val_cnt = val_cnt;
        offset += used_len;
        parsed++;
    }

    uint8_t result = UART_SPEC_RESULT_CODE_SUCCESS;
    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *event_report = xiot_event_occurred_message_create(ids, did_get(), siid, eiid, arg, parsed);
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
    if (!joyinside_iot_cloud_is_connected() || !did_get()) {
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
    
    xiot_prop_info_t *infos = heap_caps_malloc((count) * sizeof(xiot_prop_info_t) + (count) * sizeof(xiot_prop_val_t), 
                                                MALLOC_CAP_SPIRAM);
    if (!infos) {
        joyinside_log_err("OOM at protocol_prop_notify alloc %d", 
            (count) * sizeof(xiot_prop_info_t) + (count) * sizeof(xiot_prop_val_t));
        reset_req_notify_all_timeout(5*60);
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
        infos[i].did = did_get()?did_get():"@@@@@@@@";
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
            reset_req_notify_all_timeout(5*60); //notify failed, retry 5m
        } else {
            reset_req_notify_all_timeout(3*60*60); //notify success, retry 3hour
        }
        char *json = cJSON_PrintUnformatted(prop_report);
        if (json) {
            joyinside_log_debug("protocol_prop_notify: %s", json);
            cJSON_free(json);
        }
        cJSON_Delete(prop_report);
    } else {
        result = UART_SPEC_RESULT_CODE_UNKNOWN_ERR;
        reset_req_notify_all_timeout(5*60);
    }

    for (int i = 0; i < parsed; i++) {
        property_value_release(&vals[i]);
    }
    heap_caps_free(infos);
    protocol_prop_notify_rsp(result);
}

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

        info->did = did_get()?did_get():"@@@@@@@@";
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
        (p_result->infos + p_result->index)->did = did_get()?did_get():"@@@@@@@@";
        (p_result->infos + p_result->index)->siid = info->siid;
        (p_result->infos + p_result->index)->piid = info->piid;

        switch(info->siid) {
            case SRV_DEVINFO_ID:
                service_devinfo_read(info->piid, p_result->prop_result + p_result->index);
                p_result->index ++;
                break;
            case SRV_WIFI_ID:
                service_wifi_read(info->piid, p_result->prop_result + p_result->index);
                p_result->index ++;
                break;
            case SRV_OTA_ID: 
                result_code_parse(UART_PROTOCOL_ERR_UNDEFINED, p_result->prop_result + p_result->index);
                p_result->index ++;
                break;
            case SRV_SPEAKER_ID:
                service_speaker_read(info->piid, p_result->prop_result + p_result->index);
                p_result->index ++;
                break;
            case SRV_TIMER_ID:
                service_timer_read(info->piid, p_result->prop_result + p_result->index);
                p_result->index ++;
                break;
            case SRV_JOYINSIDE_ID:
                service_joyinside_read(info->piid, p_result->prop_result + p_result->index);
                p_result->index ++;
                break;
            case SRV_ALARM_ID:
                service_alarm_read(info->piid, p_result->prop_result + p_result->index);
                p_result->index ++;
                break;
            case SRV_MIC_ID:
                service_mic_read(info->piid, p_result->prop_result + p_result->index);
                p_result->index ++;
                break;
            case SRV_VOICEPRINT_ID:
                vp_xiot_read(info->piid, p_result->prop_result + p_result->index);
                p_result->index ++;
                break;
            default: {
                if (offset + 8 >= PROTOCOL_PAYLOAD_MAX_SIZE) {
                    joyinside_log_err("prop read payload full, report err siid=%u piid=%u", info->siid, info->piid);
                    if (p_result->index < p_result->cap) {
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
    }
    if (protocol_cnt > 0) {
        payload[0] = protocol_cnt;
        if (!uart_protocol_send(PROTOCOL_CMD_PROP_READ, PROTOCOL_CMD_PROP_READ_RSP, 
                    payload, offset, PROTOCOL_PROP_READ_RESULT_TIMEOUT, protocol_prop_read_rsp_cb, (void *)p_result)) {
            //Uart send failed, return the busy info to cloud
            for ( i = 0; i < prop_cnt; i++) {
                xiot_prop_info_t *info = read_prop_params->info + i;
                if (info->siid == SRV_DEVINFO_ID || 
                    info->siid == SRV_WIFI_ID || 
                    info->siid == SRV_OTA_ID ||
                    info->siid == SRV_TIMER_ID || 
                    info->siid == SRV_SPEAKER_ID ||
                    info->siid == SRV_JOYINSIDE_ID ||
                    info->siid == SRV_ALARM_ID ||
                    info->siid == SRV_MIC_ID ||
                    info->siid == SRV_VOICEPRINT_ID) {
                        continue;
                    }
                if (p_result->index >= p_result->cap) {
                    break;
                }
                (p_result->infos + p_result->index)->did = did_get()?did_get():"@@@@@@@@";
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

static int16_t value_to_protocol_impl(xiot_prop_val_t *val, uint8_t *payload, uint16_t cap, int depth);

static int xiot_type_to_uart_format(xiot_prop_val_t *val)
{
    switch (val->type) {
    case XIOT_PROPERTY_TYPE_BOOL:       return UART_XIOT_FORMAT_BOOL;
    case XIOT_PROPERTY_TYPE_UINT8:      return UART_XIOT_FORMAT_UINT8;
    case XIOT_PROPERTY_TYPE_UINT16:     return UART_XIOT_FORMAT_UINT16;
    case XIOT_PROPERTY_TYPE_UINT32:     return UART_XIOT_FORMAT_UINT32;
    case XIOT_PROPERTY_TYPE_INT8:       return UART_XIOT_FORMAT_INT8;
    case XIOT_PROPERTY_TYPE_INT16:      return UART_XIOT_FORMAT_INT16;
    case XIOT_PROPERTY_TYPE_INT32:      return UART_XIOT_FORMAT_INT32;
    case XIOT_PROPERTY_TYPE_FLOAT:      /* 下行 FLOAT 统一走 NUMBER */
    case XIOT_PROPERTY_TYPE_NUMBER:     return UART_XIOT_FORMAT_NUMBER;
    case XIOT_PROPERTY_TYPE_STRING:     return UART_XIOT_FORMAT_STRING;
    case XIOT_PROPERTY_TYPE_COMBINATION: return UART_XIOT_FORMAT_COMBINATION;
    default:                            return -1;
    }
}

static uint16_t value_body_to_protocol_impl(xiot_prop_val_t *val, uint8_t *payload, uint16_t cap, int depth)
{
    uint16_t offset = 0;
    switch (val->type) {
    case XIOT_PROPERTY_TYPE_BOOL:
        if (cap < 1) return 0;
        payload[offset++] = val->u ? 1 : 0;
        break;
    case XIOT_PROPERTY_TYPE_UINT8:
        if (cap < 1) return 0;
        payload[offset++] = (uint8_t)val->u;
        break;
    case XIOT_PROPERTY_TYPE_UINT16:
        if (cap < 2) return 0;
        PAYLOAD_SET_UINT16(payload, offset, (uint16_t)val->u);
        break;
    case XIOT_PROPERTY_TYPE_UINT32:
        if (cap < 4) return 0;
        PAYLOAD_SET_UINT32(payload, offset, (uint32_t)val->u);
        break;
    case XIOT_PROPERTY_TYPE_INT8:
        if (cap < 1) return 0;
        payload[offset++] = (int8_t)val->i;
        break;
    case XIOT_PROPERTY_TYPE_INT16:
        if (cap < 2) return 0;
        PAYLOAD_SET_I16(payload, offset, (int16_t)val->i);
        break;
    case XIOT_PROPERTY_TYPE_INT32:
        if (cap < 4) return 0;
        PAYLOAD_SET_I32(payload, offset, (int32_t)val->i);
        break;
    case XIOT_PROPERTY_TYPE_FLOAT:
    case XIOT_PROPERTY_TYPE_NUMBER:
        //为了兼容MCU的处理能力，把下行的Flaot都使用数值的方式进行下发处理
        if (cap < 9) return 0;   /* bit(1) + 8字节数值 */
        payload[offset++] = 6;
        int64_t __value = (int64_t)(val->f * 1000000);
        PAYLOAD_SET_I32(payload, offset, (int32_t)(__value >> 32));
        PAYLOAD_SET_I32(payload, offset, (int32_t)__value);
        break;
    case XIOT_PROPERTY_TYPE_STRING: {
        const char *s = val->s ? val->s : "";
        size_t slen = strlen(s);
        if (slen > 255) {
            joyinside_log_debug("slen is too long, truncated");
            slen = 255;
        }
        if (cap < (uint16_t)(1 + slen)) return 0;
        payload[offset++] = (uint8_t)slen;
        memcpy(&payload[offset], s, slen);
        offset += slen;
        break;
    }
    case XIOT_PROPERTY_TYPE_COMBINATION: {
        if (depth > PROP_VALUE_MAX_COMB_DEPTH) return 0; /* 组合类型嵌套超限 */
        if (cap < 1) return 0;   /* 子项数量(1) */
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

static int16_t value_to_protocol_impl(xiot_prop_val_t *val, uint8_t *payload, uint16_t cap, int depth)
{
    if (!val || !payload) return 0;
    int fmt = xiot_type_to_uart_format(val);
    if (fmt < 0 || cap < 1) return 0;
    uint16_t body = value_body_to_protocol_impl(val, payload + 1, cap - 1, depth);
    if (body == 0) return 0;
    payload[0] = (uint8_t)fmt;
    return (int16_t)(1 + body);
}

static int16_t values_to_protocol(xiot_prop_val_t vals[], int val_cnt, uint8_t *payload, uint16_t cap)
{
    if (!vals || !payload || val_cnt < 1) return 0;

    if (val_cnt == 1) {
        return value_to_protocol_impl(&vals[0], payload, cap, 0);
    }
    if (val_cnt > 255) return 0;

    int fmt = xiot_type_to_uart_format(&vals[0]);
    if (fmt < 0) return 0;
    for (int i = 1; i < val_cnt; i++) {
        if (xiot_type_to_uart_format(&vals[i]) != fmt) return 0;
    }

    if (cap < 3) return 0;   /* type(1) + 元素数量(1) + 元素类型(1) */
    uint16_t offset = 0;
    payload[offset++] = UART_XIOT_FORMAT_ARRAY;
    payload[offset++] = (uint8_t)val_cnt;
    payload[offset++] = (uint8_t)fmt;
    for (int i = 0; i < val_cnt; i++) {
        uint16_t sub = value_body_to_protocol_impl(&vals[i], &payload[offset], cap - offset, 0);
        if (sub == 0) return 0;
        offset += sub;
    }
    return (int16_t)offset;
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
        info->did = did_get()?did_get():"@@@@@@@@";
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

    int service_change_count[MODULE_SRV_COUNT] = {0x00};   //有属性变化的服务
#define DEVINFO_CHANGE_INDEX    0
#define WIFI_CHANGE_INDEX       1
#define OTA_CHANGE_INDEX        2
#define SPEAKER_CHANGE_INDEX    3
#define TIMER_CHANGE_INDEX    4
#define JOYINSIDE_CHANGE_INDEX    5
#define ALARM_CHANGE_INDEX    6
#define MIC_CHANGE_INDEX    7
#define VP_CHANGE_INDEX     8
    int devinfo_prop_change[SRV_DEVINFO_PROP_COUNT] = {0x00};
    int wifi_prop_change[SRV_WIFI_PROP_COUNT] = {0x00};
    int ota_prop_change[SRV_OTA_PROP_COUNT] = {0x00};
    int speaker_prop_change[SRV_SPEAKER_PROP_COUNT] = {0x00};
    int timer_prop_change[SRV_TIME_PROP_COUNT] = {0x00};
    int joyinside_prop_change[SRV_JOYINSIDE_PROP_COUNT] = {0x00};
    int alarm_prop_change[SRV_ALARM_PROP_COUNT] = {0x00};
    int mic_prop_change[SRV_MIC_PROP_COUNT] = {0x00};
    int voiceprint_prop_change[SRV_VOICEPRINT_PROP_COUNT] = {0x00};
    
    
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
        p_result->infos[p_result->index].did = did_get()?did_get():"@@@@@@@@";
        p_result->infos[p_result->index].siid = info->siid;
        p_result->infos[p_result->index].piid = info->piid;
        switch(info->siid) {
            case SRV_DEVINFO_ID :
            case SRV_WIFI_ID:
            case SRV_OTA_ID:
                p_result->prop_result[p_result->index].status = -1;
                p_result->prop_result[p_result->index].description = "Not support this proptery";
                p_result->index += 1;
                break;
            case SRV_SPEAKER_ID:
                speaker_prop_change[service_change_count[SPEAKER_CHANGE_INDEX]++] = info->piid;
                service_speaker_write(info->piid, val, &(p_result->prop_result[p_result->index]));
                p_result->index += 1;
                break;
            case SRV_TIMER_ID:
                timer_prop_change[service_change_count[TIMER_CHANGE_INDEX]++] = info->piid;
                service_timer_write(info->piid, val, &(p_result->prop_result[p_result->index]));
                p_result->index += 1;
                break;
            case SRV_JOYINSIDE_ID:
                joyinside_prop_change[service_change_count[JOYINSIDE_CHANGE_INDEX]++] = info->piid;
                service_joyinside_write(info->piid, val, &(p_result->prop_result[p_result->index]));
                p_result->index += 1;
                break;
            case SRV_ALARM_ID:
                alarm_prop_change[service_change_count[ALARM_CHANGE_INDEX]++] = info->piid;
                service_alarm_write(info->piid, val, &(p_result->prop_result[p_result->index]));
                p_result->index += 1;
                break;
            case SRV_MIC_ID:
                mic_prop_change[service_change_count[MIC_CHANGE_INDEX]++] = info->piid;
                service_mic_write(info->piid, val, &(p_result->prop_result[p_result->index]));
                p_result->index += 1;
                break;
            case SRV_VOICEPRINT_ID: {
                xiot_prop_result_t *vp_result = &(p_result->prop_result[p_result->index]);
                vp_xiot_write(info->piid, val, vp_result);
                /* 只有本地真正生效的属性才补一次 change，避免把被拒的值上报给 APP */
                if (vp_result->status == 0 &&
                    service_change_count[VP_CHANGE_INDEX] < SRV_VOICEPRINT_PROP_COUNT) {
                    voiceprint_prop_change[service_change_count[VP_CHANGE_INDEX]++] = info->piid;
                }
                p_result->index += 1;
            } break;
            default: {
                /* MCU端处理 */
                if (offset + 8 >= PROTOCOL_PAYLOAD_MAX_SIZE) {
                    joyinside_log_err("prop write payload full, report err siid=%u piid=%u", info->siid, info->piid);
                    if (p_result->index < p_result->cap) {
                        p_result->infos[p_result->index].did = did_get()?did_get():"@@@@@@@@";
                        p_result->infos[p_result->index].siid = info->siid;
                        p_result->infos[p_result->index].piid = info->piid;
                        p_result->prop_result[p_result->index].status = -1;
                        p_result->prop_result[p_result->index].description = "Too many properties";
                        p_result->prop_result[p_result->index].val.type = XIOT_PROPERTY_TYPE_UNKOWN;
                        p_result->index += 1;
                    }
                } else {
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
            } break;
        }
    }

    if (protocol_cnt > 0) { //有一部分需要MCU处理，所以需要等MCU的回复后，再发送
        payload[0] = protocol_cnt;
        if (!uart_protocol_send(PROTOCOL_CMD_METHOD_WEITE, PROTOCOL_CMD_METHOD_WRITE_RSP, 
                payload, offset, PROTOCOL_PROP_WRITE_RESULT_TIMEOUT, protocol_prop_write_rsp_cb, (void *)p_result)) {
            for ( i = 0; i < prop_cnt; i++) {
                xiot_prop_info_t *info = write_prop_params->info + i;
                if (info->siid == SRV_DEVINFO_ID || 
                    info->siid == SRV_OTA_ID || 
                    info->siid == SRV_WIFI_ID ||
                    info->siid == SRV_SPEAKER_ID || 
                    info->siid == SRV_TIMER_ID || 
                    info->siid == SRV_JOYINSIDE_ID ||
                    info->siid == SRV_MIC_ID ||
                    info->siid == SRV_ALARM_ID ||
                    info->siid == SRV_VOICEPRINT_ID ) {
                        continue;
                    }
                if (p_result->index >= p_result->cap) {
                    break;
                }
                (p_result->infos + p_result->index)->did = did_get()?did_get():"@@@@@@@@";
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
    
    //上报由Write触发的Change属性
    for (i = 0; i < MODULE_SRV_COUNT; i++) {
        if (service_change_count[i] > 0) {
            switch(i) {
                case DEVINFO_CHANGE_INDEX:
                case WIFI_CHANGE_INDEX:
                case OTA_CHANGE_INDEX:
                    break;
                case SPEAKER_CHANGE_INDEX:
                    service_speaker_change(service_change_count[i], speaker_prop_change);
                    break;
                case TIMER_CHANGE_INDEX:
                    service_timer_change(service_change_count[i], timer_prop_change);
                    break;
                case JOYINSIDE_CHANGE_INDEX:
                    service_joyinside_change(service_change_count[i], joyinside_prop_change);
                    break;
                case ALARM_CHANGE_INDEX:
                    service_alarm_change(service_change_count[i], alarm_prop_change);
                    break;
                case MIC_CHANGE_INDEX:
                    service_mic_change(service_change_count[i], mic_prop_change);
                    break;
                case VP_CHANGE_INDEX:
                    vp_xiot_change(service_change_count[i], voiceprint_prop_change);
                    break;
                default:
                    break;
            }
        }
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
    results.action.info.did = did_get()?did_get():"@@@@@@@@";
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
                xiot_prop_val_t *vals = NULL;
                int val_cnt = 0;
                if (property_values_set(type, &payload[offset], payload_len - offset, &vals, &val_cnt, &used_len) != 0) {
                    joyinside_log_err("rsp parse value failed at arg %d", i);
                    results.action.arg_cnt = i;
                    break;
                }
                results.action.args[i].vals = vals;
                results.action.args[i].val_cnt = val_cnt;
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
        uint16_t vlen = values_to_protocol(action_in->actions[0].args[i].vals,
                                            action_in->actions[0].args[i].val_cnt,
                                            &payload[offset], PROTOCOL_PAYLOAD_MAX_SIZE - offset);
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
    reset_req_notify_all_timeout(5*60);    //15m req next
}




