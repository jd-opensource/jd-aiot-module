#include "iot_spec.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "joyinside_log.h"
#include "esp_timer.h"

#include "app_event.h"
#include "app_mem.h"
#include "drv_at_uart.h"
#include "drv_us673.h"
#include "at_uart_service.h"
#include "svc_dev_info.h"
#include "wifi_manager.h"

#include "iot_cloud.h"
#include "iot_property.h"
#include "iot_timer.h"
#include "version.h"
#include "object_model.h"
#include "at_cmd_ids.h"

static const char *TAG = "iot_spec";

/* MCU protocol result codes carried in each per-property reply byte. */
#define UART_PROTOCOL_SUCCESS               0
#define UART_PROTOCOL_WAIT_EXECUTE          1
#define UART_PROTOCOL_ERR_UNDEFINED         (-1)
#define UART_PROTOCOL_ERR_INTERNAL          (-2)
#define UART_PROTOCOL_ERR_INVALID_ACCESSKEY (-3)
#define UART_PROTOCOL_ERR_DEVICE_NOT_FOUND  (-4)
#define UART_PROTOCOL_ERR_UNSUPPORTED_REQ   (-5)
#define UART_PROTOCOL_ERR_TIMEOUT           (-6)

/* On-wire value-format tags. */
enum {
    UART_XIOT_FORMAT_BOOL = 1,
    UART_XIOT_FORMAT_UINT8,
    UART_XIOT_FORMAT_UINT16,
    UART_XIOT_FORMAT_UINT32,
    UART_XIOT_FORMAT_INT8,
    UART_XIOT_FORMAT_INT16,
    UART_XIOT_FORMAT_INT32,
    UART_XIOT_FORMAT_FLOAT,
    UART_XIOT_FORMAT_STRING,
    UART_XIOT_FORMAT_HEX,
    UART_XIOT_FORMAT_NUMBER,
    UART_XIOT_FORMAT_ARRAY,
    UART_XIOT_FORMAT_COMBINATION,
};

#define SPEC_PAYLOAD_MAX             512
#define SPEC_PROP_READ_TIMEOUT       1000
#define SPEC_PROP_WRITE_TIMEOUT      1000
#define SPEC_INVOKE_ACTION_TIMEOUT   1000

#define SPEC_NOTIFY_FIRST_SEC        10
#define SPEC_NOTIFY_RETRY_SEC        (5 * 60)
#define SPEC_NOTIFY_OK_SEC           (3 * 60 * 60)

/* Big-endian pack/unpack helpers. */
#define READ_U16_BE(p)  ((uint16_t)((p)[0] << 8 | (p)[1]))
#define READ_U32_BE(p)  ((uint32_t)((p)[0] << 24 | (p)[1] << 16 | (p)[2] << 8 | (p)[3]))
#define READ_I16_BE(p)  ((int16_t)READ_U16_BE(p))
#define READ_I32_BE(p)  ((int32_t)READ_U32_BE(p))
#define PAYLOAD_SET_UINT16(buf, off, val)              \
    do {                                               \
        (buf)[(off)++] = (uint8_t)(((val) >> 8) & 0xFF); \
        (buf)[(off)++] = (uint8_t)((val) & 0xFF);      \
    } while (0)
#define PAYLOAD_SET_UINT32(buf, off, val)                \
    do {                                                 \
        (buf)[(off)++] = (uint8_t)(((val) >> 24) & 0xFF); \
        (buf)[(off)++] = (uint8_t)(((val) >> 16) & 0xFF); \
        (buf)[(off)++] = (uint8_t)(((val) >> 8) & 0xFF);  \
        (buf)[(off)++] = (uint8_t)((val) & 0xFF);        \
    } while (0)
#define PAYLOAD_SET_I16(buf, off, val)  PAYLOAD_SET_UINT16(buf, off, (uint16_t)(val))
#define PAYLOAD_SET_I32(buf, off, val)  PAYLOAD_SET_UINT32(buf, off, (uint32_t)(val))

#define SPEC_RESULT_PROP    0
#define SPEC_RESULT_ACTION  1

typedef struct {
    char             *id;
    int               index;
    int               prop_cnt;   /* capacity of infos/prop_result (guards callback writes) */
    xiot_prop_info_t *infos;
    int               result_type;
    union {
        xiot_prop_result_t   *prop_result;
        xiot_action_result_t *action_result;
    };
} spec_result_t;

static esp_timer_handle_t s_poll_timer;
static bool s_notify_module_on_poll;

/* DID is fixed per boot; cache it so the pointer stays valid across MCU round-trips. */
static char s_did[64];

static const char *iot_spec_did(void)
{
    /* 缓存并返回设备 DID。 */
    if (s_did[0] == '\0') {
        if (dev_info_get(KV_DEV_DID, s_did, sizeof(s_did)) != ESP_OK || s_did[0] == '\0') {
            return NULL;
        }
    }
    return s_did;
}

static bool iot_spec_link_ready(void)
{
    /* 检查云链路、客户端与设备标识是否就绪。 */
    return iot_cloud_is_connected() && iot_cloud_get_client() != NULL && iot_spec_did() != NULL;
}

static void spec_result_release(spec_result_t *p)
{
    /* 释放属性或动作结果及其嵌套资源。 */
    if (!p) {
        return;
    }
    if (p->result_type == SPEC_RESULT_PROP && p->prop_result) {
        for (int i = 0; i < p->index; i++) {
            if (p->prop_result[i].val.type == XIOT_PROPERTY_TYPE_STRING && p->prop_result[i].val.s) {
                app_mem_free(p->prop_result[i].val.s);
                p->prop_result[i].val.s = NULL;
            } else if (p->prop_result[i].val.type == XIOT_PROPERTY_TYPE_COMBINATION) {
                /* 定时器读结果以组合值持有嵌套属性。 */
                iot_timer_combination_release(&p->prop_result[i].val);
            }
        }
    } else if (p->result_type == SPEC_RESULT_ACTION && p->action_result) {
        xiot_action_result_release(p->action_result);
        app_mem_free(p->action_result);
    }
    if (p->id) {
        app_mem_free(p->id);
    }
    app_mem_free(p);
}

/* Shared UART result-code -> (status, description) map; the two result
   structs differ in layout, so each keeps a thin wrapper. */
static void result_code_lookup(int code, int *status, const char **description)
{
    /* 将协议结果码映射为云端状态与描述。 */
    switch (code) {
    case UART_PROTOCOL_SUCCESS:      *status = 0;  *description = "OK";                 break;
    case UART_PROTOCOL_WAIT_EXECUTE: *status = 0;  *description = "WAIT EXECUTE";       break;
    case UART_PROTOCOL_ERR_INTERNAL: *status = -1; *description = "INTERNAL";           break;
    case UART_PROTOCOL_ERR_INVALID_ACCESSKEY: *status = -1; *description = "INVALID ACCESSKEY"; break;
    case UART_PROTOCOL_ERR_DEVICE_NOT_FOUND:  *status = -1; *description = "DEVICE NOT FOUND";  break;
    case UART_PROTOCOL_ERR_UNSUPPORTED_REQ:   *status = -1; *description = "UNSUPPORTED REQ";   break;
    case UART_PROTOCOL_ERR_TIMEOUT:  *status = -1; *description = "TIMEOUT";            break;
    case UART_PROTOCOL_ERR_UNDEFINED:
    default:                         *status = -1; *description = "UNDEFINED";          break;
    }
}

static void result_code_parse(int code, xiot_prop_result_t *result)
{
    /* 解析属性结果码。 */
    result_code_lookup(code, &result->status, &result->description);
}

static void action_result_code_parse(int code, xiot_action_result_t *result)
{
    /* 解析动作结果码。 */
    result_code_lookup(code, &result->status, &result->description);
}

static int property_value_set(uint8_t type, const uint8_t *payload, xiot_prop_val_t *val, uint16_t *used_len)
{
    /* 校验输入并解析协议属性值。 */
    if (!payload || !val || !used_len) {
        return -1;
    }
    *used_len = 0;

    /* 按格式解析数值并记录消耗长度。 */
    switch (type) {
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
    case UART_XIOT_FORMAT_STRING: {
        uint8_t len = payload[0];
        val->s = app_mem_alloc_psram(len + 1);
        if (!val->s) {
            return -1;
        }
        val->type = XIOT_PROPERTY_TYPE_STRING;
        memcpy(val->s, payload + 1, len);
        val->s[len] = '\0';
        *used_len = 1 + len;
        break;
    }
    case UART_XIOT_FORMAT_FLOAT: {
        uint32_t tmp = READ_U32_BE(payload);
        float f32;
        memcpy(&f32, &tmp, sizeof(float));
        val->type = XIOT_PROPERTY_TYPE_FLOAT;
        val->f = (double)f32;
        *used_len = 4;
        break;
    }
    case UART_XIOT_FORMAT_NUMBER: {
        uint8_t bit = payload[0];
        int64_t n = ((int64_t)(READ_U32_BE(payload + 1)) << 32) | (READ_U32_BE(payload + 5));
        val->type = XIOT_PROPERTY_TYPE_FLOAT;
        val->f = n / 1.0 / pow(10, bit);
        *used_len = 9;
        break;
    }
    case UART_XIOT_FORMAT_COMBINATION:
    case UART_XIOT_FORMAT_ARRAY:
        /* 暂不解析组合与数组值。 */
        break;
    default:
        return -1;
    }
    return 0;
}

static uint16_t value_to_protocol(const xiot_prop_val_t *val, uint8_t *payload, uint16_t cap)
{
    /* 校验容量并初始化编码偏移。 */
    uint16_t offset = 0;
    /* 按属性类型写入协议载荷。 */
    switch (val->type) {
    case XIOT_PROPERTY_TYPE_BOOL:
        if (cap < 2) {
            return 0;
        }
        payload[offset++] = UART_XIOT_FORMAT_BOOL;
        payload[offset++] = val->u ? 1 : 0;
        break;
    case XIOT_PROPERTY_TYPE_UINT8:
        if (cap < 2) {
            return 0;
        }
        payload[offset++] = UART_XIOT_FORMAT_UINT8;
        payload[offset++] = (uint8_t)val->u;
        break;
    case XIOT_PROPERTY_TYPE_UINT16:
        if (cap < 3) {
            return 0;
        }
        payload[offset++] = UART_XIOT_FORMAT_UINT16;
        PAYLOAD_SET_UINT16(payload, offset, (uint16_t)val->u);
        break;
    case XIOT_PROPERTY_TYPE_UINT32:
        if (cap < 5) {
            return 0;
        }
        payload[offset++] = UART_XIOT_FORMAT_UINT32;
        PAYLOAD_SET_UINT32(payload, offset, (uint32_t)val->u);
        break;
    case XIOT_PROPERTY_TYPE_INT8:
        if (cap < 2) {
            return 0;
        }
        payload[offset++] = UART_XIOT_FORMAT_INT8;
        payload[offset++] = (int8_t)val->i;
        break;
    case XIOT_PROPERTY_TYPE_INT16:
        if (cap < 3) {
            return 0;
        }
        payload[offset++] = UART_XIOT_FORMAT_INT16;
        PAYLOAD_SET_I16(payload, offset, (int16_t)val->i);
        break;
    case XIOT_PROPERTY_TYPE_INT32:
        if (cap < 5) {
            return 0;
        }
        payload[offset++] = UART_XIOT_FORMAT_INT32;
        PAYLOAD_SET_I32(payload, offset, (int32_t)val->i);
        break;
    case XIOT_PROPERTY_TYPE_FLOAT:
    case XIOT_PROPERTY_TYPE_NUMBER: {
        /* MCU 使用放大 1e6 的定点数。 */
        if (cap < 10) {
            return 0;
        }
        payload[offset++] = UART_XIOT_FORMAT_NUMBER;
        payload[offset++] = 6;
        uint64_t scaled = (uint64_t)(int64_t)(val->f * 1000000);
        PAYLOAD_SET_I32(payload, offset, (int32_t)(scaled >> 32));
        PAYLOAD_SET_I32(payload, offset, (int32_t)scaled);
        break;
    }
    case XIOT_PROPERTY_TYPE_STRING: {
        uint16_t str_len = val->s ? (uint16_t)strlen(val->s) : 0;
        /* 超出固定载荷容量时放弃编码。 */
        if ((uint32_t)offset + 3 + str_len > cap) {
            return 0;
        }
        payload[offset++] = UART_XIOT_FORMAT_STRING;
        PAYLOAD_SET_UINT16(payload, offset, str_len);
        if (str_len > 0) {
            memcpy(&payload[offset], val->s, str_len);
            offset += str_len;
        }
        break;
    }
    case XIOT_PROPERTY_TYPE_COMBINATION:
        if (cap < 1) {
            return 0;
        }
        payload[offset++] = UART_XIOT_FORMAT_COMBINATION;
        break;
    default:
        return 0;
    }
    return offset;
}

static int read_result_generate(int8_t code, uint8_t type, const uint8_t *payload,
                                 xiot_prop_result_t *result, uint16_t *used_len)
{
    /* 校验并生成属性读取结果。 */
    if (!payload || !result || !used_len) {
        return -1;
    }
    *used_len = 0;
    if (code == 0) {
        if (property_value_set(type, payload, &result->val, used_len) != 0) {
            result->status = -1;
            result->description = "value parse error";
        } else {
            result->status = 0;
            result->description = "OK";
        }
    } else {
        result_code_parse(code, result);
    }
    return 0;
}

/* --- Module-side property change reports (device -> cloud) -------------------- */

static void iot_prop_change_speaker(int piid, uint8_t fmt, uint32_t value)
{
    /* 检查链路并上报扬声器属性变更。 */
    if (!iot_spec_link_ready()) {
        return;
    }
    void *client = iot_cloud_get_client();

    xiot_prop_info_t info = {0};
    xiot_prop_val_t  val  = {0};
    info.did = iot_spec_did();
    info.siid = AC_SRV_SPEAKER;
    info.piid = piid;
    val.type = fmt;
    val.u = value;

    char ids[21] = {0};
    xcp_client_get_packet_id(client, ids);
    cJSON *report = xiot_property_change_message_create(ids, &info, &val, 1);
    if (report) {
        xcp_client_send(client, report);
        cJSON_Delete(report);
    }
}

/* --- Uplink: MCU host -> cloud reports --------------------------------------- */

static void spec_ack(uint16_t rsp_cmd, uint8_t result)
{
    /* 向主机发送物模型应答。 */
    uint8_t payload = result;
    drv_at_uart_raw_send(rsp_cmd, &payload, 1);
}

static void spec_prop_change(const uint8_t *payload, uint16_t payload_len)
{
    /* 校验链路与属性变更载荷。 */
    if (!iot_spec_link_ready()) {
        spec_ack(SPEC_CMD_PROP_CHANGE_REPORT_RSP, 1);
        return;
    }
    void *client = iot_cloud_get_client();
    const char *did = iot_spec_did();

    uint16_t offset = 0;
    if (payload_len < 1) {
        spec_ack(SPEC_CMD_PROP_CHANGE_REPORT_RSP, 1);
        return;
    }
    uint8_t count = payload[offset++];
    if (count == 0) {
        spec_ack(SPEC_CMD_PROP_CHANGE_REPORT_RSP, 0);
        return;
    }

    /* 分配并解析属性列表。 */
    xiot_prop_info_t *infos = app_mem_calloc_psram(count, sizeof(xiot_prop_info_t));
    xiot_prop_val_t  *vals  = app_mem_calloc_psram(count, sizeof(xiot_prop_val_t));
    if (!infos || !vals) {
        joyinside_log_err(TAG, "OOM in prop change (%u props)", (unsigned)count);
        app_mem_free(infos);
        app_mem_free(vals);
        spec_ack(SPEC_CMD_PROP_CHANGE_REPORT_RSP, 1);
        return;
    }

    for (uint8_t i = 0; i < count; i++) {
        /* 每项至少 9 字节，截断异常帧以防越界读取。 */
        if ((uint32_t)offset + 9 > payload_len) {
            joyinside_log_warn(TAG, "prop change: truncated at prop %u (offset=%u len=%u)",
                               (unsigned)i, (unsigned)offset, (unsigned)payload_len);
            count = i;
            break;
        }
        infos[i].did = did;
        infos[i].siid = READ_U32_BE(&payload[offset]);
        offset += 4;
        infos[i].piid = READ_U32_BE(&payload[offset]);
        offset += 4;
        uint8_t type = payload[offset++];
        uint16_t used_len = 0;
        property_value_set(type, &payload[offset], &vals[i], &used_len);
        offset += used_len;
    }

    char ids[21] = {0};
    xcp_client_get_packet_id(client, ids);
    cJSON *report = xiot_property_change_message_create(ids, infos, vals, count);
    if (report) {
        xcp_client_send(client, report);
        cJSON_Delete(report);
    }

    for (uint8_t i = 0; i < count; i++) {
        if (vals[i].type == XIOT_PROPERTY_TYPE_STRING && vals[i].s) {
            app_mem_free(vals[i].s);
        }
    }
    app_mem_free(infos);
    app_mem_free(vals);
    spec_ack(SPEC_CMD_PROP_CHANGE_REPORT_RSP, 0);
}

static void spec_event_notify(const uint8_t *payload, uint16_t payload_len)
{
    /* 校验链路与事件载荷。 */
    if (!iot_spec_link_ready()) {
        spec_ack(SPEC_CMD_EVENT_TRIGGER_REPORT_RSP, 1);
        return;
    }
    void *client = iot_cloud_get_client();

    uint16_t offset = 0;
    if (payload_len < 9) {
        joyinside_log_warn(TAG, "event notify: truncated header (len=%u)", (unsigned)payload_len);
        spec_ack(SPEC_CMD_EVENT_TRIGGER_REPORT_RSP, 1);
        return;
    }
    uint32_t siid = READ_U32_BE(&payload[offset]);
    offset += 4;
    uint32_t eiid = READ_U32_BE(&payload[offset]);
    offset += 4;
    uint8_t count = payload[offset++];

    /* 分配并解析事件参数。 */
    xiot_prop_arg_t *arg = NULL;
    if (count != 0) {
        arg = app_mem_calloc_psram(count, sizeof(xiot_prop_arg_t));
        if (!arg) {
            joyinside_log_err(TAG, "OOM in event notify (%u args)", (unsigned)count);
            spec_ack(SPEC_CMD_EVENT_TRIGGER_REPORT_RSP, 1);
            return;
        }
    }

    for (int i = 0; i < count; i++) {
        /* 每项至少 5 字节，截断异常帧。 */
        if ((uint32_t)offset + 5 > payload_len) {
            joyinside_log_warn(TAG, "event notify: truncated at arg %d (offset=%u len=%u)",
                               i, (unsigned)offset, (unsigned)payload_len);
            count = (uint8_t)i;
            break;
        }
        arg[i].info.piid = READ_U32_BE(&payload[offset]);
        offset += 4;
        uint8_t type = payload[offset++];
        uint16_t used_len = 0;
        arg[i].vals = app_mem_alloc_psram(sizeof(xiot_prop_val_t));
        arg[i].val_cnt = 1;
        if (arg[i].vals) {
            property_value_set(type, &payload[offset], &arg[i].vals[0], &used_len);
        }
        offset += used_len;
    }

    uint8_t result = 0;
    char ids[21] = {0};
    xcp_client_get_packet_id(client, ids);
    cJSON *report = xiot_event_occurred_message_create(ids, iot_spec_did(), siid, eiid, arg, count);
    if (report == NULL || xcp_client_send(client, report) == -1) {
        result = 1;
    }

    for (int i = 0; i < count; i++) {
        if (arg[i].vals && arg[i].vals[0].type == XIOT_PROPERTY_TYPE_STRING && arg[i].vals[0].s) {
            app_mem_free(arg[i].vals[0].s);
        }
        app_mem_free(arg[i].vals);
    }
    app_mem_free(arg);
    cJSON_Delete(report);
    spec_ack(SPEC_CMD_EVENT_TRIGGER_REPORT_RSP, result);
}

static void spec_prop_notify(const uint8_t *payload, uint16_t payload_len)
{
    /* 校验链路与属性通知载荷。 */
    if (!iot_spec_link_ready()) {
        spec_ack(SPEC_CMD_PROP_NOTIFY_REPORT_RSP, 1);
        return;
    }
    void *client = iot_cloud_get_client();
    const char *did = iot_spec_did();

    uint16_t offset = 0;
    if (payload_len < 1) {
        joyinside_log_warn(TAG, "prop notify: empty payload");
        spec_ack(SPEC_CMD_PROP_NOTIFY_REPORT_RSP, 1);
        return;
    }
    uint8_t count = payload[offset++];
    if (count == 0) {
        spec_ack(SPEC_CMD_PROP_NOTIFY_REPORT_RSP, 0);
        iot_spec_arm_notify_all(SPEC_NOTIFY_OK_SEC);
        s_notify_module_on_poll = true;
        return;
    }

    xiot_prop_info_t *infos = app_mem_calloc_psram(count, sizeof(xiot_prop_info_t));
    xiot_prop_val_t  *vals  = app_mem_calloc_psram(count, sizeof(xiot_prop_val_t));
    if (!infos || !vals) {
        joyinside_log_err(TAG, "OOM in prop notify (%u props)", (unsigned)count);
        app_mem_free(infos);
        app_mem_free(vals);
        iot_spec_arm_notify_all(SPEC_NOTIFY_RETRY_SEC);
        return;
    }

    for (uint8_t i = 0; i < count; i++) {
        /* 每项至少 9 字节，截断异常帧。 */
        if ((uint32_t)offset + 9 > payload_len) {
            joyinside_log_warn(TAG, "prop notify: truncated at prop %u (offset=%u len=%u)",
                               (unsigned)i, (unsigned)offset, (unsigned)payload_len);
            count = i;
            break;
        }
        infos[i].did = did;
        infos[i].siid = READ_U32_BE(&payload[offset]);
        offset += 4;
        infos[i].piid = READ_U32_BE(&payload[offset]);
        offset += 4;
        uint8_t type = payload[offset++];
        uint16_t used_len = 0;
        property_value_set(type, &payload[offset], &vals[i], &used_len);
        offset += used_len;
    }

    uint8_t result = 0;
    char ids[21] = {0};
    xcp_client_get_packet_id(client, ids);
    cJSON *report = xiot_property_notify_message_create(ids, infos, vals, count);
    if (report == NULL || xcp_client_send(client, report) == -1) {
        result = 1;
        iot_spec_arm_notify_all(SPEC_NOTIFY_RETRY_SEC);   /* 通知失败，尽快重试 */
    } else {
        iot_spec_arm_notify_all(SPEC_NOTIFY_OK_SEC);       /* 通知成功，延长间隔 */
        s_notify_module_on_poll = true;
    }

    for (uint8_t i = 0; i < count; i++) {
        if (vals[i].type == XIOT_PROPERTY_TYPE_STRING && vals[i].s) {
            app_mem_free(vals[i].s);
        }
    }
    cJSON_Delete(report);
    app_mem_free(infos);
    app_mem_free(vals);
    spec_ack(SPEC_CMD_PROP_NOTIFY_REPORT_RSP, result);
}

/* --- Downlink: cloud read property ------------------------------------------- */

static void prop_read_rsp_cb(const uint8_t *payload, uint16_t payload_len, void *user_data)
{
    /* 校验上下文并解析主机读属性响应。 */
    if (user_data == NULL) {
        joyinside_log_err(TAG, "prop_read_rsp_cb: user_data is NULL");
        return;
    }
    spec_result_t *p = (spec_result_t *)user_data;
    void *client = iot_cloud_get_client();

    if (payload != NULL && payload_len > 0) {
        uint16_t offset = 0;
        uint8_t count = payload[offset++];
        for (uint8_t i = 0; i < count; i++) {
            int index = p->index;
            if (index >= p->prop_cnt) {
                joyinside_log_warn(TAG, "prop read: MCU count %u exceeds request %d, truncate",
                                   (unsigned)count, p->prop_cnt);
                break;
            }
            xiot_prop_info_t *info = p->infos + index;
            xiot_prop_result_t *result = p->prop_result + index;

            /* 每项至少 10 字节，截断异常帧。 */
            if ((uint32_t)offset + 10 > payload_len) {
                joyinside_log_warn(TAG, "prop read: truncated at prop %u (offset=%u len=%u)",
                                   (unsigned)i, (unsigned)offset, (unsigned)payload_len);
                break;
            }
            info->did = iot_spec_did();
            info->siid = READ_U32_BE(&payload[offset]);
            offset += 4;
            info->piid = READ_U32_BE(&payload[offset]);
            offset += 4;
            int8_t code = (int8_t)payload[offset++];
            uint8_t type = payload[offset++];
            uint16_t used_len = 0;
            read_result_generate(code, type, &payload[offset], result, &used_len);
            offset += used_len;
            p->index++;
        }
    } else {
        /* 空载荷表示 MCU 超时，仅回复已解析的模块属性。 */
        joyinside_log_warn(TAG, "prop read: no MCU response; replying with module props only");
    }

    /* 生成云端读属性回复并释放上下文。 */
    cJSON *reply = xiot_property_read_result_iq_create(p->id, p->infos, p->prop_result, p->index);
    if (client && reply) {
        xcp_client_send(client, reply);
    }
    cJSON_Delete(reply);
    spec_result_release(p);
}

static void module_read_fill(spec_result_t *p, const xiot_prop_info_t *info)
{
    /* 读取模块自有属性并准备输出。 */
    xiot_prop_info_t *out_info = p->infos + p->index;
    xiot_prop_result_t *out = p->prop_result + p->index;
    out_info->did = iot_spec_did();
    out_info->siid = info->siid;
    out_info->piid = info->piid;
    out->status = 0;
    out->description = "OK";

    /* 按服务读取设备、扬声器、网络或定时器状态。 */
    switch (info->siid) {
    case AC_SRV_DEV_INFO:
        switch (info->piid) {
        case AC_PROP_FIRM:
            out->val.type = XIOT_PROPERTY_TYPE_STRING;
            out->val.s = app_mem_strdup_psram(FIRM_VERSION);
            break;
        case AC_PROP_OEM:
            out->val.type = XIOT_PROPERTY_TYPE_STRING;
            out->val.s = app_mem_strdup_psram(HW_OEM);
            break;
        case AC_PROP_HW_VERSION:
            out->val.type = XIOT_PROPERTY_TYPE_STRING;
            out->val.s = app_mem_strdup_psram(HW_VERSION);
            break;
        default:
            out->status = -1;
            out->description = "Not support this piid";
            out->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
            break;
        }
        break;
    case AC_SRV_SPEAKER:
        switch (info->piid) {
        case AC_PIID_VOLUNE: {
            int vol = AUDIO_VOLUME_DEFAULT;
            dev_info_get(KV_DEV_VOL, (char *)&vol, sizeof(vol));
            out->val.type = XIOT_PROPERTY_TYPE_UINT8;
            out->val.i = vol;
            break;
        }
        case AC_PIID_AUDIO_ENABLE:
            out->val.type = XIOT_PROPERTY_TYPE_BOOL;
            out->val.u = drv_us673_get_wake_enable() ? 1 : 0;
            break;
        default:
            out->status = -1;
            out->description = "Not support this piid";
            out->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
            break;
        }
        break;
    case AC_SRV_WIFI_CONNECTIVITY:
        switch (info->piid) {
        case AC_PIID_IPV4_ADDR: {
            const char *ip = wifi_manager_get_ip();
            out->val.type = XIOT_PROPERTY_TYPE_STRING;
            out->val.s = ip ? app_mem_strdup_psram(ip) : NULL;
            break;
        }
        case AC_PIID_IPV4_SUBNET_MASK: {
            const char *mask = wifi_manager_get_mask();
            out->val.type = XIOT_PROPERTY_TYPE_STRING;
            out->val.s = mask ? app_mem_strdup_psram(mask) : NULL;
            break;
        }
        case AC_PIID_MAC_ADDR: {
            const char *mac = wifi_manager_get_mac();
            out->val.type = XIOT_PROPERTY_TYPE_STRING;
            out->val.s = mac ? app_mem_strdup_psram(mac) : NULL;
            break;
        }
        case AC_PIID_RSSI:
            out->val.type = XIOT_PROPERTY_TYPE_INT8;
            out->val.i = wifi_manager_get_rssi();
            break;
        default:
            out->status = -1;
            out->description = "Not support this piid";
            out->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
            break;
        }
        break;
    case XIOT_SRV_TIMER:
        iot_timer_prop_read_fill(info->piid, out);
        break;
    default:
        break;
    }
    p->index++;
}

void iot_spec_prop_read(const char *id, xiot_query_read_prop_params_t *read_prop_params)
{
    /* 校验请求并分配读属性结果。 */
    if (!id || !read_prop_params) {
        return;
    }
    int prop_cnt = read_prop_params->prop_cnt;

    spec_result_t *p = app_mem_alloc_psram(sizeof(spec_result_t) +
                                           prop_cnt * sizeof(xiot_prop_info_t) +
                                           prop_cnt * sizeof(xiot_prop_result_t));
    if (!p) {
        joyinside_log_err(TAG, "OOM allocating read-prop result");
        return;
    }
    memset(p, 0, sizeof(spec_result_t) + prop_cnt * sizeof(xiot_prop_info_t) + prop_cnt * sizeof(xiot_prop_result_t));
    p->id = app_mem_strdup(id);
    p->index = 0;
    p->prop_cnt = prop_cnt;
    p->infos = (xiot_prop_info_t *)((uint8_t *)p + sizeof(spec_result_t));
    p->prop_result = (xiot_prop_result_t *)((uint8_t *)p + sizeof(spec_result_t) + prop_cnt * sizeof(xiot_prop_info_t));
    p->result_type = SPEC_RESULT_PROP;

    /* 分配载荷并区分模块与 MCU 数据。 */
    uint8_t *payload = app_mem_alloc_psram(SPEC_PAYLOAD_MAX);
    if (!payload) {
        joyinside_log_err(TAG, "OOM allocating read-prop payload");
        spec_result_release(p);
        return;
    }
    memset(payload, 0, SPEC_PAYLOAD_MAX);

    uint16_t offset = 1;       /* 首字节预留 MCU 属性数量 */
    uint16_t mcu_cnt = 0;
    for (int i = 0; i < prop_cnt; i++) {
        xiot_prop_info_t *info = read_prop_params->info + i;
        if (info->siid == AC_SRV_DEV_INFO || info->siid == AC_SRV_SPEAKER ||
            info->siid == AC_SRV_WIFI_CONNECTIVITY || info->siid == XIOT_SRV_TIMER) {
            module_read_fill(p, info);
        } else {
            /* 打包 MCU 属性标识并交由主机应答。 */
            PAYLOAD_SET_UINT32(payload, offset, info->siid);
            PAYLOAD_SET_UINT32(payload, offset, info->piid);
            mcu_cnt++;
        }
    }

    void *client = iot_cloud_get_client();
    if (mcu_cnt > 0) {
        payload[0] = mcu_cnt;
        if (!drv_at_uart_send(SPEC_CMD_PROP_READ, SPEC_CMD_PROP_READ_RSP, payload, offset,
                              SPEC_PROP_READ_TIMEOUT, prop_read_rsp_cb, (void *)p)) {
            /* 主机忙时标记 MCU 属性并回复已有结果。 */
            for (int i = 0; i < prop_cnt; i++) {
                xiot_prop_info_t *info = read_prop_params->info + i;
                if (info->siid == AC_SRV_DEV_INFO || info->siid == AC_SRV_SPEAKER ||
                    info->siid == AC_SRV_WIFI_CONNECTIVITY || info->siid == XIOT_SRV_TIMER) {
                    continue;
                }
                xiot_prop_info_t *out_info = p->infos + p->index;
                xiot_prop_result_t *out = p->prop_result + p->index;
                out_info->did = iot_spec_did();
                out_info->siid = info->siid;
                out_info->piid = info->piid;
                out->status = -7;
                out->description = "Busy";
                out->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
                p->index++;
            }
            cJSON *reply = xiot_property_read_result_iq_create(p->id, p->infos, p->prop_result, p->index);
            if (client && reply) {
                xcp_client_send(client, reply);
            }
            cJSON_Delete(reply);
            spec_result_release(p);
        }
        /* 发送成功后由响应回调持有上下文并回复。 */
    } else {
        cJSON *reply = xiot_property_read_result_iq_create(p->id, p->infos, p->prop_result, p->index);
        if (client && reply) {
            xcp_client_send(client, reply);
        }
        cJSON_Delete(reply);
        spec_result_release(p);
    }
    app_mem_free(payload);
}

/* --- Downlink: cloud write property ------------------------------------------ */

static void prop_write_rsp_cb(const uint8_t *payload, uint16_t payload_len, void *user_data)
{
    /* 校验上下文并解析主机写属性响应。 */
    if (user_data == NULL) {
        joyinside_log_err(TAG, "prop_write_rsp_cb: user_data is NULL");
        return;
    }
    spec_result_t *p = (spec_result_t *)user_data;
    void *client = iot_cloud_get_client();

    if (payload != NULL && payload_len > 0) {
        uint16_t offset = 0;
        uint8_t count = payload[offset++];
        for (uint8_t i = 0; i < count; i++) {
            int index = p->index;
            if (index >= p->prop_cnt) {
                joyinside_log_warn(TAG, "prop write: MCU count %u exceeds request %d, truncate",
                                   (unsigned)count, p->prop_cnt);
                break;
            }
            /* 每项至少 9 字节，截断异常帧。 */
            if ((uint32_t)offset + 9 > payload_len) {
                joyinside_log_warn(TAG, "prop write: truncated at prop %u (offset=%u len=%u)",
                                   (unsigned)i, (unsigned)offset, (unsigned)payload_len);
                break;
            }
            xiot_prop_info_t *info = p->infos + index;
            xiot_prop_result_t *result = p->prop_result + index;
            info->did = iot_spec_did();
            info->siid = READ_U32_BE(&payload[offset]);
            offset += 4;
            info->piid = READ_U32_BE(&payload[offset]);
            offset += 4;
            int8_t code = (int8_t)payload[offset++];
            result_code_parse(code, result);
            p->index++;
        }
    } else {
        /* 空载荷表示 MCU 超时，仅回复已解析的模块结果。 */
        joyinside_log_warn(TAG, "prop write: no MCU response; replying with module results only");
    }

    /* 生成云端写属性回复并释放上下文。 */
    cJSON *reply = xiot_property_write_result_iq_create(p->id, p->infos, p->prop_result, p->index);
    if (client && reply) {
        xcp_client_send(client, reply);
    }
    cJSON_Delete(reply);
    spec_result_release(p);
}

static void module_write_speaker(const xiot_prop_info_t *info, const xiot_prop_val_t *val)
{
    /* 应用扬声器属性并回报状态。 */
    if (info->piid == AC_PIID_VOLUNE) {
        int vol = (int)val->i;
        joyinside_log_info(TAG, "cloud set volume: %d", vol);
        dev_info_set(KV_DEV_VOL, &vol, sizeof(vol));
        app_event_post_data(APP_EVT_VOLUME_CHANGED, &vol, sizeof(vol));
        /* 通过音量变更事件通知 MCU 主机。 */
        iot_prop_change_speaker(AC_PIID_VOLUNE, XIOT_PROPERTY_TYPE_UINT8, (uint32_t)vol);
    } else if (info->piid == AC_PIID_AUDIO_ENABLE) {
        bool enable = (bool)val->u;
        joyinside_log_info(TAG, "cloud set audio_enable: %d", (int)enable);
        /* 状态变化时更新 US673，并异步通知。 */
        if (enable != drv_us673_get_wake_enable()) {
            drv_us673_set_wake_enable(enable);
            uint8_t enabled = enable ? 1 : 0;
            app_event_post_data(APP_EVT_AUDIO_ENABLE_CHANGED, &enabled, sizeof(enabled));
        }
        iot_prop_change_speaker(AC_PIID_AUDIO_ENABLE, XIOT_PROPERTY_TYPE_BOOL, enable ? 1 : 0);
    }
}

void iot_spec_prop_write(const char *id, xiot_query_write_prop_params_t *write_prop_params)
{
    /* 校验请求并分配写属性结果。 */
    if (!id || !write_prop_params) {
        return;
    }
    int prop_cnt = write_prop_params->prop_cnt;

    spec_result_t *p = app_mem_alloc_psram(sizeof(spec_result_t) +
                                           prop_cnt * sizeof(xiot_prop_info_t) +
                                           prop_cnt * sizeof(xiot_prop_result_t));
    if (!p) {
        joyinside_log_err(TAG, "OOM allocating write-prop result");
        return;
    }
    memset(p, 0, sizeof(spec_result_t) + prop_cnt * sizeof(xiot_prop_info_t) + prop_cnt * sizeof(xiot_prop_result_t));
    p->id = app_mem_strdup(id);
    p->index = 0;
    p->prop_cnt = prop_cnt;
    p->infos = (xiot_prop_info_t *)((uint8_t *)p + sizeof(spec_result_t));
    p->prop_result = (xiot_prop_result_t *)((uint8_t *)p + sizeof(spec_result_t) + prop_cnt * sizeof(xiot_prop_info_t));
    p->result_type = SPEC_RESULT_PROP;

    uint8_t *payload = app_mem_alloc_psram(SPEC_PAYLOAD_MAX);
    if (!payload) {
        joyinside_log_err(TAG, "OOM allocating write-prop payload");
        spec_result_release(p);
        return;
    }
    memset(payload, 0, SPEC_PAYLOAD_MAX);

    uint16_t offset = 1;       /* 首字节预留 MCU 属性数量 */
    uint16_t mcu_cnt = 0;
    for (int i = 0; i < prop_cnt; i++) {
        xiot_prop_info_t *info = write_prop_params->info + i;
        xiot_prop_val_t *val = write_prop_params->vals + i;
        if (info->siid == AC_SRV_SPEAKER) {
            p->infos[p->index].did = iot_spec_did();
            p->infos[p->index].siid = info->siid;
            p->infos[p->index].piid = info->piid;
            p->prop_result[p->index].status = 0;
            p->prop_result[p->index].description = "OK";
            p->index++;
            module_write_speaker(info, val);
        } else if (info->siid == XIOT_SRV_TIMER) {
            p->infos[p->index].did = iot_spec_did();
            p->infos[p->index].siid = info->siid;
            p->infos[p->index].piid = info->piid;
            p->prop_result[p->index].status = 0;
            p->prop_result[p->index].description = "OK";
            iot_timer_prop_write(info->piid, val, &p->prop_result[p->index]);
            p->index++;
        } else {
            /* 在容量范围内打包属性标识和值。 */
            if (offset + 8 > SPEC_PAYLOAD_MAX) {
                joyinside_log_warn(TAG, "write payload full; dropping MCU prop siid=%d piid=%d",
                         (int)info->siid, (int)info->piid);
                continue;
            }
            uint16_t saved = offset;
            PAYLOAD_SET_UINT32(payload, offset, info->siid);
            PAYLOAD_SET_UINT32(payload, offset, info->piid);
            uint16_t n = value_to_protocol(val, &payload[offset], SPEC_PAYLOAD_MAX - offset);
            if (n == 0) {
                offset = saved;   /* 值无法容纳，回退属性标识 */
                joyinside_log_warn(TAG, "write payload full; dropping MCU prop siid=%d piid=%d",
                         (int)info->siid, (int)info->piid);
                continue;
            }
            offset += n;
            mcu_cnt++;
        }
    }

    void *client = iot_cloud_get_client();
    if (mcu_cnt > 0) {
        payload[0] = mcu_cnt;
        if (!drv_at_uart_send(SPEC_CMD_METHOD_WRITE, SPEC_CMD_METHOD_WRITE_RSP, payload, offset,
                              SPEC_PROP_WRITE_TIMEOUT, prop_write_rsp_cb, (void *)p)) {
            for (int i = 0; i < prop_cnt; i++) {
                xiot_prop_info_t *info = write_prop_params->info + i;
                if (info->siid == AC_SRV_SPEAKER || info->siid == XIOT_SRV_TIMER) {
                    continue;
                }
                xiot_prop_info_t *out_info = p->infos + p->index;
                xiot_prop_result_t *out = p->prop_result + p->index;
                out_info->did = iot_spec_did();
                out_info->siid = info->siid;
                out_info->piid = info->piid;
                out->status = -7;
                out->description = "Busy";
                out->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
                p->index++;
            }
            cJSON *reply = xiot_property_write_result_iq_create(p->id, p->infos, p->prop_result, p->index);
            if (client && reply) {
                xcp_client_send(client, reply);
            }
            cJSON_Delete(reply);
            spec_result_release(p);
        }
        /* 发送成功后由响应回调持有上下文并回复。 */
    } else {
        cJSON *reply = xiot_property_write_result_iq_create(p->id, p->infos, p->prop_result, p->index);
        if (client && reply) {
            xcp_client_send(client, reply);
        }
        cJSON_Delete(reply);
        spec_result_release(p);
    }
    app_mem_free(payload);
}

/* --- Downlink: cloud invoke action (non-OTA) --------------------------------- */

static void invoke_action_rsp_cb(const uint8_t *payload, uint16_t payload_len, void *user_data)
{
    /* 校验上下文并解析主机动作响应。 */
    if (user_data == NULL) {
        joyinside_log_err(TAG, "invoke_action_rsp_cb: user_data is NULL");
        return;
    }
    spec_result_t *p = (spec_result_t *)user_data;
    void *client = iot_cloud_get_client();

    /* 解析动作状态与返回参数。 */
    xiot_action_result_t results = {0};
    results.action.info.did = iot_spec_did();

    if (payload != NULL && payload_len > 0) {
        if (payload_len < 9) {
            joyinside_log_warn(TAG, "invoke action: truncated header (len=%u)", (unsigned)payload_len);
            results.status = -1;
            results.description = "TIMEOUT";
            results.action.arg_cnt = 0;
            results.action.args = NULL;
            goto invoke_reply;
        }
        uint16_t offset = 0;
        results.action.info.siid = READ_U32_BE(&payload[offset]);
        offset += 4;
        results.action.info.aiid = READ_U32_BE(&payload[offset]);
        offset += 4;
        int8_t code = (int8_t)payload[offset++];
        action_result_code_parse(code, &results);
        results.action.arg_cnt = payload[offset++];
        if (results.action.arg_cnt == 0) {
            results.action.args = NULL;
        } else {
            results.action.args = app_mem_calloc_psram(results.action.arg_cnt, sizeof(xiot_prop_arg_t));
            if (results.action.args == NULL) {
                joyinside_log_err(TAG, "OOM in invoke-action response");
                spec_result_release(p);
                return;
            }
            for (int i = 0; i < results.action.arg_cnt; i++) {
                /* 每项至少 5 字节，截断异常帧。 */
                if ((uint32_t)offset + 5 > payload_len) {
                    joyinside_log_warn(TAG, "invoke action: truncated at arg %d (offset=%u len=%u)",
                                       i, (unsigned)offset, (unsigned)payload_len);
                    results.action.arg_cnt = (uint8_t)i;
                    break;
                }
                results.action.args[i].info.piid = READ_U32_BE(&payload[offset]);
                offset += 4;
                uint8_t type = payload[offset++];
                uint16_t used_len = 0;
                results.action.args[i].val_cnt = 1;
                results.action.args[i].vals = app_mem_alloc_psram(sizeof(xiot_prop_val_t));
                if (results.action.args[i].vals) {
                    property_value_set(type, &payload[offset], &results.action.args[i].vals[0], &used_len);
                }
                offset += used_len;
            }
        }
    } else {
        /* 空载荷表示 MCU 超时，回复超时结果。 */
        joyinside_log_warn(TAG, "invoke action: no MCU response; replying TIMEOUT");
        results.status = -1;
        results.description = "TIMEOUT";
        results.action.arg_cnt = 0;
        results.action.args = NULL;
    }

invoke_reply:
    /* 生成云端动作回复并释放资源。 */
    cJSON *reply = xiot_action_result_iq_create(p->id, &results, 1);
    if (client && reply) {
        xcp_client_send(client, reply);
    }
    xiot_action_result_release(&results);
    cJSON_Delete(reply);
    spec_result_release(p);
}

void iot_spec_invoke_action(const char *id, xiot_query_action_params_t *action_in)
{
    /* 校验动作请求并分配响应上下文。 */
    if (!id || !action_in || action_in->action_cnt < 1) {
        return;
    }

    spec_result_t *p = app_mem_alloc_psram(sizeof(spec_result_t));
    if (!p) {
        joyinside_log_err(TAG, "OOM allocating action result");
        return;
    }
    memset(p, 0, sizeof(spec_result_t));
    p->id = app_mem_strdup(id);
    p->index = 0;
    p->infos = NULL;
    p->action_result = NULL;
    p->result_type = SPEC_RESULT_ACTION;

    uint8_t *payload = app_mem_alloc_psram(SPEC_PAYLOAD_MAX);
    if (!payload) {
        joyinside_log_err(TAG, "OOM allocating action payload");
        spec_result_release(p);
        return;
    }
    memset(payload, 0, SPEC_PAYLOAD_MAX);

    /* 打包动作标识与参数。 */
    uint16_t offset = 0;
    xiot_action_t *action = &action_in->actions[0];
    PAYLOAD_SET_UINT32(payload, offset, action->info.siid);
    PAYLOAD_SET_UINT32(payload, offset, action->info.aiid);
    int arg_cnt = action->arg_cnt;
    uint16_t arg_cnt_pos = offset;
    payload[offset++] = 0;             /* 稍后回填实际打包数量 */
    uint8_t packed = 0;
    for (int i = 0; i < arg_cnt; i++) {
        if (offset + 4 > SPEC_PAYLOAD_MAX) {
            joyinside_log_warn(TAG, "action payload full; truncating args at %d/%d", i, arg_cnt);
            break;
        }
        uint16_t saved = offset;
        PAYLOAD_SET_UINT32(payload, offset, action->args[i].info.piid);
        uint16_t n = value_to_protocol(action->args[i].vals, &payload[offset], SPEC_PAYLOAD_MAX - offset);
        if (n == 0) {
            offset = saved;
            joyinside_log_warn(TAG, "action payload full; truncating args at %d/%d", i, arg_cnt);
            break;
        }
        offset += n;
        packed++;
    }
    payload[arg_cnt_pos] = packed;

    if (!drv_at_uart_send(SPEC_CMD_METHOD_INVOKE_ACTION, SPEC_CMD_METHOD_INVOKE_ACTION_RSP, payload, offset,
                          SPEC_INVOKE_ACTION_TIMEOUT, invoke_action_rsp_cb, (void *)p)) {
        void *client = iot_cloud_get_client();
        xiot_action_result_t results = {0};
        results.status = -7;
        results.description = "BUSY";
        results.action.arg_cnt = 0;
        results.action.args = NULL;
        results.action.info = action->info;

        cJSON *reply = xiot_action_result_iq_create(id, &results, 1);
        if (client && reply) {
            xcp_client_send(client, reply);
        }
        xiot_action_result_release(&results);
        cJSON_Delete(reply);
        spec_result_release(p);
    }
    /* 发送成功后由响应回调持有上下文并回复。 */
    app_mem_free(payload);
}

/* --- Notify-all poll (device asks the MCU host to report every property) ------ */

static void protocol_req_notify_all(void)
{
    /* 请求主机上报全部属性。 */
    drv_at_uart_raw_send(SPEC_CMD_REQ_PROP_NOTIFY_ALL, NULL, 0);
}

static void poll_timer_cb(void *arg)
{
    /* 链路可用时触发全量属性轮询。 */
    (void)arg;
    if (!iot_cloud_is_connected()) {
        return;   /* 链路断开，重连回调会重新启动 */
    }
    if (s_notify_module_on_poll) {
        s_notify_module_on_poll = false;
        iot_property_module_notify(iot_cloud_get_client());
    }
    protocol_req_notify_all();
    /* 60 秒后重试，主机通知成功后延长至 3 小时。 */
    iot_spec_arm_notify_all(60);
}

void iot_spec_arm_notify_all(int32_t timeout_sec)
{
    /* 按指定延时重置全量通知定时器。 */
    if (!s_poll_timer) {
        return;
    }
    s_notify_module_on_poll = false;
    esp_timer_stop(s_poll_timer);   /* 未运行时忽略无效状态错误 */
    esp_timer_start_once(s_poll_timer, (uint64_t)timeout_sec * 1000000ULL);
}

/* --- Uplink AT-frame router (registered with svc_at_uart) -------------------- */

static void iot_spec_on_at_frame(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx)
{
    /* 校验并路由物模型 AT 帧。 */
    (void)ctx;
    if (!payload || len == 0) {
        joyinside_log_warn(TAG, "empty object-model frame 0x%04X", (unsigned)action_id);
        return;
    }
    switch (action_id) {
    case SPEC_CMD_PROP_CHANGE_REPORT:
        spec_prop_change(payload, len);
        break;
    case SPEC_CMD_EVENT_TRIGGER_REPORT:
        spec_event_notify(payload, len);
        break;
    case SPEC_CMD_PROP_NOTIFY_REPORT:
        spec_prop_notify(payload, len);
        break;
    default:
        joyinside_log_warn(TAG, "unrouted object-model frame 0x%04X", (unsigned)action_id);
        break;
    }
}

void iot_spec_init(void)
{
    /* 创建全量通知定时器并注册 AT 处理器。 */
    if (s_poll_timer == NULL) {
        const esp_timer_create_args_t args = {
            .callback = poll_timer_cb,
            .name = "iot_notify_all",
        };
        if (esp_timer_create(&args, &s_poll_timer) != ESP_OK) {
            joyinside_log_err(TAG, "Failed to create notify-all timer");
        }
    }
    svc_at_uart_set_spec_handler(iot_spec_on_at_frame, NULL);
    joyinside_log_info(TAG, "iot_spec bridge ready (object-model <-> AT)");
}
