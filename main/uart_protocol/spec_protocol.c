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
    protocol_result_t *p_result = (protocol_result_t *)user_data;

    if (p_result->id) free(p_result->id);
    if (p_result->infos) free(p_result->infos);
    if (p_result->result_type == SPEC_PROTOCOL_RESULT_PROP) {
        if (p_result->prop_result) {
            for(int i = 0; i < p_result->index; i++) {
                if (p_result->prop_result[i].val.type == XIOT_PROPERTY_TYPE_STRING) {
                    free(p_result->prop_result[i].val.s);
                } 
            }
            free(p_result->prop_result);
        } 
    } else if (p_result->result_type == SPEC_PROTOCOL_RESULT_ACTION) {
        if (p_result->action_result) {
            xiot_action_result_release(p_result->action_result);
            free(p_result->action_result);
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
        val->i = (int32_t)payload[0];
        *used_len = 1;
        break;
    case UART_XIOT_FORMAT_INT16:
        val->type = XIOT_PROPERTY_TYPE_INT16;
        val->i = (int32_t)READ_I16_BE(payload);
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
        val->s = heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM);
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
    // case UART_XIOT_FORMAT_DOUBLE:
    //     val->type = XIOT_PROPERTY_TYPE_FLOAT;
    //     uint64_t tmp = READ_U64_BE(payload);
    //     memcpy(&val->f, &tmp, sizeof(double));
    //     *used_len = 8;
    //     break;
    case UART_XIOT_FORMAT_COMBINATION:
    case UART_XIOT_FORMAT_ARRAY:
        // uint16_t offset = 0;
        // uint8_t parse_len = 0;
        // uint8_t count = payload[offset++];
        // uint8_t type = payload[offset++];
        // for (uint8_t i = 0; i < count; i++) {
        //     property_value_set(type, &payload[offset], &val[i], &parse_len);
        //     *used_len += parse_len;
        // }
        break;
    default:
        return -1;
    }
    return 0;
}

void protocol_prop_change_rsp(uint8_t *payload,  uint16_t payload_len)
{
    uart_protocol_send(PROTOCOL_CMD_PROP_CHANGE_REPORT_RSP, 0, payload, payload_len, 0, NULL, NULL);
}

void protocol_prop_change(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_ERROR, payload, payload_len);
    uint16_t offset = 0;
    uint8_t count = payload[offset++];

    xiot_prop_info_t *infos = heap_caps_malloc(count * sizeof(xiot_prop_info_t), MALLOC_CAP_SPIRAM);
    memset(infos, 0, count * sizeof(xiot_prop_info_t));
    xiot_prop_val_t *vals = heap_caps_malloc(count * sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
    memset(vals, 0, count * sizeof(xiot_prop_val_t));

    for (uint8_t i = 0; i < count; i++) {
        infos[i].did = global_get_did();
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
    joyinside_log_debug("protocol_prop_change: %s", cJSON_Print(prop_report));

    for (int i = 0; i < count; i++) {
        if (vals[i].type == XIOT_PROPERTY_TYPE_STRING) {
            free(vals[i].s);
        }
    }
    free(infos);
    free(vals);

    cJSON_Delete(prop_report);
}

void protocol_event_notify_rsp(uint8_t *payload, uint16_t payload_len)
{
    uart_protocol_send(PROTOCOL_CMD_EVENT_TRIGGER_REPORT_RSP, 0, payload, payload_len, 0, NULL, NULL);
}

void protocol_event_notify(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    uint16_t offset = 0;
    uint32_t siid = READ_U32_BE(&payload[offset]);
    offset += 4;

    uint32_t eiid = READ_U32_BE(&payload[offset]);
    offset += 4;
    uint8_t count = payload[offset++];
    xiot_prop_arg_t arg[1] = {0};
    arg->vals = heap_caps_malloc(count * sizeof(xiot_prop_arg_t), MALLOC_CAP_SPIRAM);
    arg->val_cnt = count;

    for (int i = 0; i < count; i++) {
        arg->info.piid = READ_U32_BE(&payload[offset]);
        offset += 4;
        uint8_t type = payload[offset++];
        uint16_t used_len = 0;
        property_value_set(type, &payload[offset], &arg->vals[i], &used_len);
        offset += used_len;
    }

    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *event_report = xiot_event_occurred_message_create(ids, global_get_did(), siid, eiid, arg, 1);
    xcp_client_send(get_xcp_client_ctx(), event_report);
    // joyinside_log_debug("protocol_event_notify: %s", cJSON_Print(event_report));
    cJSON_Delete(event_report);
}

void protocol_prop_notify_rsp(uint8_t *payload, uint16_t payload_len)
{
    uart_protocol_send(PROTOCOL_CMD_PROP_NOTIFY_REPORT_RSP, 0, payload, payload_len, 0, NULL, NULL);
}

void protocol_prop_notify(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    uint16_t offset = 0;
    uint8_t count = payload[offset++];

    xiot_prop_info_t *infos = heap_caps_malloc(count * sizeof(xiot_prop_info_t), MALLOC_CAP_SPIRAM);
    memset(infos, 0, count * sizeof(xiot_prop_info_t));
    xiot_prop_val_t *vals = heap_caps_malloc(count * sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
    memset(vals, 0, count * sizeof(xiot_prop_val_t));

    for (uint8_t i = 0; i < count; i++) {
        infos[i].did = global_get_did();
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
    cJSON *prop_report = xiot_property_notify_message_create(ids, infos, vals, count);
    xcp_client_send(get_xcp_client_ctx(), prop_report);
    joyinside_log_debug("protocol_prop_notify: %s", cJSON_Print(prop_report));

    for (int i = 0; i < count; i++) {
        if (vals[i].type == XIOT_PROPERTY_TYPE_STRING) {
            free(vals[i].s);
        }
    }
    free(infos);
    free(vals);

    cJSON_Delete(prop_report);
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
#define PROTOCOL_PROP_READ_RESULT_TIMEOUT       (200)
#define PROTOCOL_PROP_WRITE_RESULT_TIMEOUT      (200)
#define PROTOCOL_PROP_INVOKE_ACTION_TIMEOUT     (200)

#include "object_model.h"

int read_result_generate(uint8_t type, uint8_t *payload, xiot_prop_result_t *result, uint16_t *used_len)
{
    if (!payload || !result || !used_len) {
        return -1;
    }
    *used_len = 0;

    int ret = property_value_set(type, payload, &result->val, used_len);
    if (ret != 0) {
        result_code_parse(ret, result);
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

    uint16_t offset = 0;
    uint8_t count = payload[offset++];

    for (uint8_t i = 0; i < count; i++) {

        int index = p_result->index;
        xiot_prop_info_t *info = p_result->infos + index;
        xiot_prop_result_t *result = p_result->prop_result + index;

        info[index].did = global_get_did();
        info[index].siid = READ_U32_BE(&payload[offset]);
        offset += 4;
        info[index].piid = READ_U32_BE(&payload[offset]);
        offset += 4;
        
        uint8_t type = payload[offset++];
        
        uint16_t used_len = 0;
        read_result_generate(type, &payload[offset], result, &used_len);
        offset += used_len;
    }

    cJSON *prop_result = xiot_property_read_result_iq_create(p_result->id, p_result->infos, p_result->prop_result, p_result->index);
    xcp_client_send(get_xcp_client_ctx(), prop_result);
    protocol_result_release(p_result);
}

void protocol_prop_read(const char *id, xiot_query_read_prop_params_t *read_prop_params)
{
    int prop_cnt = read_prop_params->prop_cnt;

    protocol_result_t *p_result = heap_caps_malloc(sizeof(protocol_result_t), MALLOC_CAP_SPIRAM);
    p_result->id = strdup(id);
    p_result->index = 0;
    p_result->infos = heap_caps_malloc(prop_cnt * sizeof(xiot_prop_info_t), MALLOC_CAP_SPIRAM);
    p_result->prop_result = heap_caps_malloc(prop_cnt * sizeof(xiot_prop_result_t), MALLOC_CAP_SPIRAM);
    p_result->result_type = SPEC_PROTOCOL_RESULT_PROP;

    uint8_t *payload = heap_caps_malloc(PROTOCOL_PAYLOAD_MAX_SZIE, MALLOC_CAP_SPIRAM);
    if (payload == NULL) {
        joyinside_log_err("protocol_prop_read: malloc failed");
    }
    memset(payload, 0, PROTOCOL_PAYLOAD_MAX_SZIE);

    uint16_t offset = 0;
    uint16_t protocol_cnt = 0;
    offset += 1;
    for(int i = 0; i < prop_cnt; i++) {
        xiot_prop_info_t *info = read_prop_params->info + i;
        if ((info->siid == AC_SRV_SPEAKER) || (info->siid == AC_SRV_WIFI_CONNECTIVITY) || (info->siid == AC_SRV_DIALOGUE)) {
            (p_result->infos + p_result->index)->did = info->did;
            (p_result->infos + p_result->index)->siid = info->siid;
            (p_result->infos + p_result->index)->piid = info->piid;
            /* example */
            // (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_UINT8;
            // (p_result->prop_result + p_result->index)->val.u = 0;
        } else {
            PAYLOAD_SET_UINT32(payload, offset, info->siid);
            PAYLOAD_SET_UINT32(payload, offset, info->piid);
            protocol_cnt++;
        }
    }
    payload[0] = protocol_cnt;
    uart_protocol_send(PROTOCOL_CMD_PROP_READ, PROTOCOL_CMD_PROP_READ_RSP, payload, offset, PROTOCOL_PROP_READ_RESULT_TIMEOUT, protocol_prop_read_rsp_cb, (void *)p_result);
    free(payload);    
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
        payload[offset++] = UART_XIOT_FORMAT_FLOAT;
        PAYLOAD_SET_FLOAT(payload, offset, val->f);
        break;
    case XIOT_PROPERTY_TYPE_STRING:
        payload[offset++] = UART_XIOT_FORMAT_STRING;
        uint16_t str_len = strlen(val->s);
        PAYLOAD_SET_UINT16(payload, offset, str_len);
        memcpy(&payload[offset], val->s, str_len);
        offset += str_len;
        break;
    case XIOT_PROPERTY_TYPE_COMBINATION:
        payload[offset++] = UART_XIOT_FORMAT_COMBINATION;
        break;
    case XIOT_PROPERTY_TYPE_NUMBER:
        payload[offset++] = UART_XIOT_FORMAT_NUMBER;
        PAYLOAD_SET_DOUBLE(payload, offset, val->f);
        break;
    default:
        return 0;
    }
    return offset;
}

void protocol_prop_write_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    if (user_data == NULL) {
        joyinside_log_err("user_data(protocol_result_t) is NULL");
        return;
    }

    protocol_result_t *p_result = (protocol_result_t *)user_data;
    

    uint16_t offset = 0;
    uint8_t count = payload[offset++];

    for (uint8_t i = 0; i < count; i++) {
        int index = p_result->index;
        xiot_prop_info_t *info = p_result->infos + index;
        xiot_prop_result_t *result = p_result->prop_result + index;
        info[index].did = global_get_did();
        info[index].siid = READ_U32_BE(&payload[offset]);
        offset += 4;
        info[index].piid = READ_U32_BE(&payload[offset]);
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
    int prop_cnt = write_prop_params->prop_cnt;

    protocol_result_t *p_result = heap_caps_malloc(sizeof(protocol_result_t), MALLOC_CAP_SPIRAM);
    p_result->id = strdup(id);
    p_result->index = 0;
    p_result->infos = heap_caps_malloc(write_prop_params->prop_cnt * sizeof(xiot_prop_info_t), MALLOC_CAP_SPIRAM);
    p_result->prop_result = heap_caps_malloc(write_prop_params->prop_cnt * sizeof(xiot_prop_result_t), MALLOC_CAP_SPIRAM);
    p_result->result_type = SPEC_PROTOCOL_RESULT_PROP;

    uint8_t *payload = heap_caps_malloc(PROTOCOL_PAYLOAD_MAX_SZIE, MALLOC_CAP_SPIRAM);
    if (payload == NULL) {
        joyinside_log_err("heap_caps_malloc failed");
        return;
    }
    memset(payload, 0, PROTOCOL_PAYLOAD_MAX_SZIE);

    uint16_t offset = 0;
    uint16_t protocol_cnt = 0;
    offset += 1;
    for (int i = 0; i < prop_cnt; i++) {
        xiot_prop_info_t *info = write_prop_params->info + i;
        xiot_prop_val_t *val = write_prop_params->vals + i;
        /* 模组端处理 */
        if ((info->siid == AC_SRV_SPEAKER) || (info->siid == AC_SRV_DIALOGUE)) {
            p_result->infos[p_result->index].did = info->did;
            p_result->infos[p_result->index].siid = info->siid;
            p_result->infos[p_result->index].piid = info->piid;
            p_result->prop_result[p_result->index].status = 0;
            p_result->prop_result[p_result->index].description = "OK";
            p_result->index += 1;
            
            if (info->piid == AC_PIID_VOLUNE) {
                uint8_t volume = (uint8_t)val->f;

            } else if (info->piid == AC_PIID_MUTE) {
                bool mute = (bool)val->u;
            } else if (info->piid == AC_PIID_DIALOGUE_MODE) {
                // 0: 自然对话 1:按压
            }
        } else {
            /* MCU端处理 */
            PAYLOAD_SET_UINT32(payload, offset, info->siid);
            PAYLOAD_SET_UINT32(payload, offset, info->piid);
            offset += value_to_protocol(val, &payload[offset]);
            protocol_cnt++;
        }
        
    }
    payload[0] = protocol_cnt;
    uart_protocol_send(PROTOCOL_CMD_METHOD_WEITE, PROTOCOL_CMD_METHOD_WRITE_RSP, payload, offset, PROTOCOL_PROP_WRITE_RESULT_TIMEOUT, protocol_prop_write_rsp_cb, (void *)p_result);
    free(payload);
}

void protocol_invoke_action_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    if (user_data == NULL) {
        joyinside_log_err("user_data(msg_id) is NULL");
        return ;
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
    uint8_t code = payload[offset++];
    results.action.arg_cnt = payload[offset++];
    results.action.args = heap_caps_malloc(results.action.arg_cnt * sizeof(xiot_prop_arg_t), MALLOC_CAP_SPIRAM);
    if (results.action.args == NULL) {
        joyinside_log_err("heap_caps_malloc failed");
        return;
    }
    for (int i = 0; i < results.action.arg_cnt; i++) {
        results.action.args[i].info.piid = READ_U32_BE(&payload[offset]);
        offset += 4;
        uint8_t type = payload[offset++];
        uint16_t used_len = 0;
        property_value_set(type, &payload[offset], results.action.args[i].vals, &used_len);
        offset += used_len;
    }

    cJSON *action_result = xiot_action_result_iq_create(ids, &results, 1);
    xcp_client_send(get_xcp_client_ctx(), action_result);
    xiot_action_result_release(&results);
    cJSON_Delete(action_result);
    protocol_result_release(p_result);
}

void protocol_invoke_action(const char *id, xiot_query_action_params_t *action_in)
{
    int action_cnt = (uint8_t)action_in->action_cnt;

    protocol_result_t *p_result = heap_caps_malloc(sizeof(protocol_result_t), MALLOC_CAP_SPIRAM);
    p_result->id = strdup(id);
    p_result->index = 0;
    p_result->infos = NULL;
    p_result->action_result = NULL;
    p_result->result_type = SPEC_PROTOCOL_RESULT_ACTION;

    uint8_t *payload = heap_caps_malloc(PROTOCOL_PAYLOAD_MAX_SZIE, MALLOC_CAP_SPIRAM);
    if (payload == NULL) {
        joyinside_log_err("heap_caps_malloc failed");
        return;
    }
    memset(payload, 0, PROTOCOL_PAYLOAD_MAX_SZIE);

    uint16_t offset = 0;
    PAYLOAD_SET_UINT32(payload, offset, action_in->actions[0].info.siid);
    PAYLOAD_SET_UINT32(payload, offset, action_in->actions[0].info.aiid);
    int prop_cnt = action_in->actions[0].arg_cnt;
    payload[offset++] = (uint8_t)prop_cnt;
    for (int i = 0; i < prop_cnt; i++) {
        PAYLOAD_SET_UINT32(payload, offset, action_in->actions[0].args[i].info.piid);
        value_to_protocol(action_in->actions[0].args[i].vals, &payload[offset]);
    }

    uart_protocol_send(PROTOCOL_CMD_METHOD_INVOKE_ACTION, PROTOCOL_CMD_METHOD_INVOKE_ACTION_RSP, payload, offset, PROTOCOL_PROP_INVOKE_ACTION_TIMEOUT, protocol_invoke_action_rsp_cb, (void *)p_result);
    free(payload);
}




