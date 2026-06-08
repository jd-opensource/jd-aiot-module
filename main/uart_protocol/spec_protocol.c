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
#include "afe.h"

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

extern void joyinside_set_vol(int vol);
extern void audio_enable(bool enable);
extern bool get_audio_enable();

extern void app_get_dev_switch(uint8_t *out);
extern void app_get_power_on_state(uint8_t *out);
extern void app_get_light_brightness(uint8_t *out);
extern void app_get_light_switch(uint8_t *out);
extern void app_set_dev_switch(uint8_t value);
extern void app_set_power_on_state(uint8_t value);
extern void app_set_light_brightness(uint8_t value);
extern void app_set_light_switch(uint8_t value);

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

static void protocol_prop_change_speaker_vol(uint8_t vol)
{
    if (!joyinside_iot_cloud_is_connected() || !global_get_did()) {
        return;
    }
    xiot_prop_info_t info = {0x00};
    xiot_prop_val_t val = {0x00};

    info.did = global_get_did();
    info.siid = AC_SRV_SPEAKER;
    info.piid = AC_PIID_VOLUNE;
    val.type = UART_XIOT_FORMAT_UINT8;
    val.u = vol;

    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_report = xiot_property_change_message_create(ids, &info, &val, 1);
    xcp_client_send(get_xcp_client_ctx(), prop_report);
    joyinside_log_debug("protocol_prop_change: %s", cJSON_Print(prop_report));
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
    val.type = UART_XIOT_FORMAT_BOOL;
    val.u = enable?1:0;

    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_report = xiot_property_change_message_create(ids, &info, &val, 1);
    xcp_client_send(get_xcp_client_ctx(), prop_report);
    joyinside_log_debug("protocol_prop_change: %s", cJSON_Print(prop_report));
    cJSON_Delete(prop_report);
    return;
}

void protocol_prop_change_plug_switch(uint8_t value)
{
    joyinside_log_debug("[PLUG] prop_change PLUG_SWITCH value=%d", value);
    if (!joyinside_iot_cloud_is_connected() || !global_get_did()) {
        return;
    }
    xiot_prop_info_t info = {0x00};
    xiot_prop_val_t val = {0x00};

    info.did = global_get_did();
    info.siid = AC_SRV_PLUG;
    info.piid = AC_PIID_PLUG_SWITCH;
    val.type = UART_XIOT_FORMAT_BOOL;
    val.u = value;

    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_report = xiot_property_change_message_create(ids, &info, &val, 1);
    xcp_client_send(get_xcp_client_ctx(), prop_report);
    cJSON_Delete(prop_report);
}

void protocol_prop_change_power_on_state(uint8_t value)
{
    joyinside_log_debug("[PLUG] prop_change POWER_ON_STATE value=%d", value);
    if (!joyinside_iot_cloud_is_connected() || !global_get_did()) {
        return;
    }
    xiot_prop_info_t info = {0x00};
    xiot_prop_val_t val = {0x00};

    info.did = global_get_did();
    info.siid = AC_SRV_PLUG;
    info.piid = AC_PIID_POWER_ON_STATE;
    val.type = UART_XIOT_FORMAT_UINT8;
    val.u = value;

    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_report = xiot_property_change_message_create(ids, &info, &val, 1);
    xcp_client_send(get_xcp_client_ctx(), prop_report);
    cJSON_Delete(prop_report);
}

void protocol_prop_change_light_brightness(uint8_t value)
{
    joyinside_log_debug("[LIGHT] prop_change LIGHT_BRIGHTNESS value=%d", value);
    if (!joyinside_iot_cloud_is_connected() || !global_get_did()) {
        return;
    }
    xiot_prop_info_t info = {0x00};
    xiot_prop_val_t val = {0x00};

    info.did = global_get_did();
    info.siid = AC_SRV_LIGHT;
    info.piid = AC_PIID_LIGHT_BRIGHTNESS;
    val.type = UART_XIOT_FORMAT_UINT8;
    val.u = value;

    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_report = xiot_property_change_message_create(ids, &info, &val, 1);
    xcp_client_send(get_xcp_client_ctx(), prop_report);
    cJSON_Delete(prop_report);
}

void protocol_prop_change_light_switch(uint8_t value)
{
    joyinside_log_debug("[LIGHT] prop_change LIGHT_SWITCH value=%d", value);
    if (!joyinside_iot_cloud_is_connected() || !global_get_did()) {
        return;
    }
    xiot_prop_info_t info = {0x00};
    xiot_prop_val_t val = {0x00};

    info.did = global_get_did();
    info.siid = AC_SRV_LIGHT;
    info.piid = AC_PIID_LIGHT_SWITCH;
    val.type = UART_XIOT_FORMAT_BOOL;
    val.u = value;

    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *prop_report = xiot_property_change_message_create(ids, &info, &val, 1);
    xcp_client_send(get_xcp_client_ctx(), prop_report);
    cJSON_Delete(prop_report);
}

void protocol_prop_notify_req(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    joyinside_log_debug("[NOTIFY_REQ] 0x0204 triggered, payload_len=%d", payload_len);
    if (!joyinside_iot_cloud_is_connected() || !global_get_did()) {
        uint8_t rsp[1] = {0x01};
        uart_protocol_raw_send(PROTOCOL_CMD_PROP_NOTIFY_RSP, rsp, 1);
        return;
    }

    uint16_t offset = 0;
    uint8_t count = payload[offset++];

    xiot_prop_info_t *infos = heap_caps_malloc(count * sizeof(xiot_prop_info_t), MALLOC_CAP_SPIRAM);
    if (!infos) {
        uint8_t rsp[1] = {0x01};
        uart_protocol_raw_send(PROTOCOL_CMD_PROP_NOTIFY_RSP, rsp, 1);
        return;
    }
    xiot_prop_val_t *vals = heap_caps_malloc(count * sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
    if (!vals) {
        uint8_t rsp[1] = {0x01};
        uart_protocol_raw_send(PROTOCOL_CMD_PROP_NOTIFY_RSP, rsp, 1);
        heap_caps_free(infos);
        return;
    }
    memset(infos, 0, count * sizeof(xiot_prop_info_t));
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

    for (int i = 0; i < count; i++) {
        if (vals[i].type == XIOT_PROPERTY_TYPE_STRING && vals[i].s) {
            heap_caps_free(vals[i].s);
        }
    }
    heap_caps_free(infos);
    heap_caps_free(vals);
    cJSON_Delete(prop_report);

    uint8_t rsp[1] = {0x00};
    uart_protocol_raw_send(PROTOCOL_CMD_PROP_NOTIFY_RSP, rsp, 1);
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
        protocol_prop_change_rsp(1);
        return;
    }

    joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, payload, payload_len);
    uint16_t offset = 0;
    uint8_t count = payload[offset++];

    xiot_prop_info_t *infos = heap_caps_malloc(count * sizeof(xiot_prop_info_t), MALLOC_CAP_SPIRAM);
    if (!infos) {
        protocol_prop_change_rsp(1);
        joyinside_log_err("OOM at alloc infos mem in prop change.");
        return;
    }
    memset(infos, 0, count * sizeof(xiot_prop_info_t));
    xiot_prop_val_t *vals = heap_caps_malloc(count * sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
    if (!vals) {
        protocol_prop_change_rsp(1);
        joyinside_log_err("OOM at alloc vals mem in prop change.");
        heap_caps_free(infos);
        return;
    }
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
    if (prop_report) {
        xcp_client_send(get_xcp_client_ctx(), prop_report);
        joyinside_log_debug("protocol_prop_change: %s", cJSON_Print(prop_report));
        cJSON_Delete(prop_report);
    }
    for (int i = 0; i < count; i++) {
        if (vals[i].type == XIOT_PROPERTY_TYPE_STRING && vals[i].s) {
            heap_caps_free(vals[i].s);
            vals[i].s = NULL;
        }
    }
    heap_caps_free(infos);
    heap_caps_free(vals);
    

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
    if (!joyinside_iot_cloud_is_connected() || !global_get_did()) {
         protocol_event_notify_rsp(1);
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
            return;
        }
    }
    
    for (int i = 0; i < count; i++) {
        (arg + i)->info.piid = READ_U32_BE(&payload[offset]);
        offset += 4;
        uint8_t type = payload[offset++];
        uint16_t used_len = 0;
        (arg + i)->vals = heap_caps_malloc(1 * sizeof(xiot_prop_arg_t), MALLOC_CAP_SPIRAM);
        property_value_set(type, &payload[offset], (arg + i)->vals, &used_len);
        (arg + i)->val_cnt = 1;
        offset += used_len;
    }

    uint8_t result = 0;
    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *event_report = xiot_event_occurred_message_create(ids, global_get_did(), siid, eiid, arg, count);
    if (xcp_client_send(get_xcp_client_ctx(), event_report) == -1) {
        result = 1;
    }

    for (int i = 0; i < count; i++) {
        heap_caps_free((arg + i)->vals);
    }
    if (arg) {
        heap_caps_free(arg);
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

void protocol_prop_notify(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    if (!joyinside_iot_cloud_is_connected() || !global_get_did()) {
        protocol_prop_notify_rsp(1);
        return;
    }

    uint8_t result = 0;
    uint16_t offset = 0;
    uint8_t count = payload[offset++];

    printf("count = %u", count);
    
    xiot_prop_info_t *infos = heap_caps_malloc((count) * sizeof(xiot_prop_info_t) + (count) * sizeof(xiot_prop_val_t), 
                                                MALLOC_CAP_SPIRAM);
    if (!infos) {
        joyinside_log_err("OOM at protocol_prop_notify alloc %d", 
            (count) * sizeof(xiot_prop_info_t) + (count) * sizeof(xiot_prop_val_t));
        reset_req_notify_all_timeout(5*60);
        return;
    }
    
    xiot_prop_val_t *vals = (xiot_prop_val_t *)(((uint8_t *)infos) + (count * sizeof(xiot_prop_info_t)));
    memset(infos, 0, count * sizeof(xiot_prop_info_t) + count * sizeof(xiot_prop_val_t));
    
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
    if (xcp_client_send(get_xcp_client_ctx(), prop_report) == -1) {
        result = 1;
        reset_req_notify_all_timeout(5*60); //notify failed, retry 5m
    } else {
        reset_req_notify_all_timeout(3*60*60); //notify success, retry 3hour
    }
    joyinside_log_debug("protocol_prop_notify: %s", cJSON_Print(prop_report));

    for (int i = 0; i < count; i++) {
        if (vals[i].type == XIOT_PROPERTY_TYPE_STRING) {
            heap_caps_free(vals[i].s);
        }
    }
    cJSON_Delete(prop_report);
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
        joyinside_log_err("protocol_prop_read_rsp_cb: user_data is NULL");
        return;
    }

    protocol_result_t *p_result = (protocol_result_t *)user_data;

    uint16_t offset = 0; uint8_t i = 0;
    uint8_t count = payload[offset++];

    for (i = 0; i < count; i++) {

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

    protocol_result_t *p_result = heap_caps_malloc(sizeof(protocol_result_t) + \
                                                    prop_cnt * sizeof(xiot_prop_info_t) + \
                                                    prop_cnt * sizeof(xiot_prop_result_t),
                                                    MALLOC_CAP_SPIRAM);
    if (!p_result) {
        joyinside_log_err("OOM at alloc read properties result.");
        return;
    }
    memset(p_result, 0x00, sizeof(protocol_result_t) + (prop_cnt * sizeof(xiot_prop_info_t)) + (prop_cnt * sizeof(xiot_prop_result_t)));
    p_result->id = strdup(id);
    p_result->index = 0;
    p_result->infos = (xiot_prop_info_t *)((uint8_t *)p_result + sizeof(protocol_result_t));
    p_result->prop_result = (xiot_prop_result_t *)((uint8_t *)p_result + sizeof(protocol_result_t) + prop_cnt * sizeof(xiot_prop_info_t) );
    p_result->result_type = SPEC_PROTOCOL_RESULT_PROP;

    uint8_t *payload = heap_caps_malloc(PROTOCOL_PAYLOAD_MAX_SZIE, MALLOC_CAP_SPIRAM);
    if (payload == NULL) {
        joyinside_log_err("protocol_prop_read: malloc failed");
        free(p_result->id);
        heap_caps_free(p_result);
        return;
    }
    memset(payload, 0, PROTOCOL_PAYLOAD_MAX_SZIE);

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
        case AC_SRV_PLUG:
        {
            switch(info->piid) {
            case AC_PIID_PLUG_SWITCH:
                joyinside_log_debug("[PLUG] prop_read PLUG_SWITCH");
                (p_result->infos + p_result->index)->did = global_get_did();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = 0;
                (p_result->prop_result + p_result->index)->description = "OK";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_BOOL;
                { uint8_t v; app_get_dev_switch(&v); (p_result->prop_result + p_result->index)->val.u = v; joyinside_log_debug("[PLUG] prop_read PLUG_SWITCH value=%d", v); }
                p_result->index ++;
                break;
            case AC_PIID_POWER_ON_STATE:
                joyinside_log_debug("[PLUG] prop_read POWER_ON_STATE");
                (p_result->infos + p_result->index)->did = global_get_did();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = 0;
                (p_result->prop_result + p_result->index)->description = "OK";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_UINT8;
                { uint8_t v; app_get_power_on_state(&v); (p_result->prop_result + p_result->index)->val.u = v; joyinside_log_debug("[PLUG] prop_read POWER_ON_STATE value=%d", v); }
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
        case AC_SRV_LIGHT:
        {
            switch(info->piid) {
            case AC_PIID_LIGHT_BRIGHTNESS:
                joyinside_log_debug("[LIGHT] prop_read LIGHT_BRIGHTNESS");
                (p_result->infos + p_result->index)->did = global_get_did();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = 0;
                (p_result->prop_result + p_result->index)->description = "OK";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_UINT8;
                { uint8_t v; app_get_light_brightness(&v); (p_result->prop_result + p_result->index)->val.u = v; joyinside_log_debug("[LIGHT] prop_read LIGHT_BRIGHTNESS value=%d", v); }
                p_result->index ++;
                break;
            case AC_PIID_LIGHT_SWITCH:
                joyinside_log_debug("[LIGHT] prop_read LIGHT_SWITCH");
                (p_result->infos + p_result->index)->did = global_get_did();
                (p_result->infos + p_result->index)->siid = info->siid;
                (p_result->infos + p_result->index)->piid = info->piid;
                (p_result->prop_result + p_result->index)->status = 0;
                (p_result->prop_result + p_result->index)->description = "OK";
                (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_BOOL;
                { uint8_t v; app_get_light_switch(&v); (p_result->prop_result + p_result->index)->val.u = v; joyinside_log_debug("[LIGHT] prop_read LIGHT_SWITCH value=%d", v); }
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
                if (info->siid == AC_SRV_DEV_INFO || info->siid == AC_SRV_OTA || 
                    info->siid == AC_SRV_OTA || info->siid == AC_SRV_WIFI_CONNECTIVITY) {
                        continue;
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
    heap_caps_free(payload);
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
        uint64_t __value = (uint64_t)(val->f * 1000000);
        PAYLOAD_SET_UINT32(payload, offset, (__value >> 32) & 0xFFFFFFFF);
        PAYLOAD_SET_UINT32(payload, offset, __value & 0xFFFFFFFF);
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
    case XIOT_PROPERTY_TYPE_COMBINATION:
        payload[offset++] = UART_XIOT_FORMAT_COMBINATION;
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
    p_result->id = strdup(id);
    p_result->index = 0;
    p_result->infos = (xiot_prop_info_t *)(((uint8_t *)p_result) + sizeof(protocol_result_t));
    p_result->prop_result = (xiot_prop_result_t *)(((uint8_t *)p_result) + sizeof(protocol_result_t) + prop_cnt * sizeof(xiot_prop_info_t));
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
                uint8_t volume = (uint8_t)val->i;
                joyinside_log_debug(">>>>Set vol: %d", volume);
                joyinside_set_vol(volume);
                protocol_prop_change_speaker_vol(volume);
            } else if (info->piid == AC_PIID_AUDIO_ENABLE) {
                bool enable = (bool)val->u;
                if (enable != get_audio_enable()) {
                    audio_enable(enable);
                    protocol_write_audio_enable_notify(enable);
                    protocol_prop_change_speaker_enable(enable?1:0);
                }
            }
        } else if (info->siid == AC_SRV_PLUG) {
            p_result->infos[p_result->index].did = global_get_did();
            p_result->infos[p_result->index].siid = info->siid;
            p_result->infos[p_result->index].piid = info->piid;
            p_result->prop_result[p_result->index].status = 0;
            p_result->prop_result[p_result->index].description = "OK";
            p_result->index += 1;

            if (info->piid == AC_PIID_PLUG_SWITCH) {
                uint8_t value = (uint8_t)val->u;
                joyinside_log_debug("[PLUG] prop_write PLUG_SWITCH value=%d", value);
                app_set_dev_switch(value);
                protocol_prop_change_plug_switch(value);
            } else if (info->piid == AC_PIID_POWER_ON_STATE) {
                uint8_t value = (uint8_t)val->u;
                joyinside_log_debug("[PLUG] prop_write POWER_ON_STATE value=%d", value);
                app_set_power_on_state(value);
                protocol_prop_change_power_on_state(value);
            }
        } else if (info->siid == AC_SRV_LIGHT) {
            p_result->infos[p_result->index].did = global_get_did();
            p_result->infos[p_result->index].siid = info->siid;
            p_result->infos[p_result->index].piid = info->piid;
            p_result->prop_result[p_result->index].status = 0;
            p_result->prop_result[p_result->index].description = "OK";
            p_result->index += 1;

            if (info->piid == AC_PIID_LIGHT_BRIGHTNESS) {
                uint8_t value = (uint8_t)val->u;
                joyinside_log_debug("[LIGHT] prop_write LIGHT_BRIGHTNESS value=%d", value);
                app_set_light_brightness(value);
                protocol_prop_change_light_brightness(value);
            } else if (info->piid == AC_PIID_LIGHT_SWITCH) {
                uint8_t value = (uint8_t)val->u;
                joyinside_log_debug("[LIGHT] prop_write LIGHT_SWITCH value=%d", value);
                app_set_light_switch(value);
                protocol_prop_change_light_switch(value);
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
            PAYLOAD_SET_UINT32(payload, offset, info->siid);
            PAYLOAD_SET_UINT32(payload, offset, info->piid);
            offset += value_to_protocol(val, &payload[offset]);
            protocol_cnt++;
        }
    }

    if (protocol_cnt > 0) { //有一部分需要MCU处理，所以需要等MCU的回复后，再发送
        payload[0] = protocol_cnt;
        if (!uart_protocol_send(PROTOCOL_CMD_METHOD_WEITE, PROTOCOL_CMD_METHOD_WRITE_RSP, 
                payload, offset, PROTOCOL_PROP_WRITE_RESULT_TIMEOUT, protocol_prop_write_rsp_cb, (void *)p_result)) {
            for ( i = 0; i < prop_cnt; i++) {
                xiot_prop_info_t *info = write_prop_params->info + i;
                if (info->siid == AC_SRV_DEV_INFO || info->siid == AC_SRV_OTA || 
                    info->siid == AC_SRV_OTA || info->siid == AC_SRV_WIFI_CONNECTIVITY) {
                        continue;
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
            return;
        }
        for (int i = 0; i < results.action.arg_cnt; i++) {
            results.action.args[i].info.piid = READ_U32_BE(&payload[offset]);
            offset += 4;
            uint8_t type = payload[offset++];
            uint16_t used_len = 0;
            results.action.args[i].val_cnt = 1;
            results.action.args[i].vals = heap_caps_malloc(sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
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
    heap_caps_free(payload);
}

void protocol_req_notify_all()
{
    //uart_protocol_send(PROTOCOL_CMD_REQ_PROP_NOTIFY_ALL, 0, NULL, 0, 0, NULL, NULL);
    uart_protocol_raw_send(PROTOCOL_CMD_REQ_PROP_NOTIFY_ALL, NULL, 0);
}

void protocol_req_notify_all_resp_cb(uint8_t *payload, uint16_t payload_len, void *user_data)
{
    joyinside_log_debug("Notify all uart resp result: %02x", payload[0]);
    reset_req_notify_all_timeout(5*60);    //15m req next
}




