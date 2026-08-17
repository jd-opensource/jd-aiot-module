#include <string.h>
#include <assert.h>
#include <time.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include <float.h>
#include <errno.h>
#include <ctype.h>
#include <stdint.h>
#include "xiot_protocol.h"
#include "hal_log.h"

typedef struct {
    int did_cnt;
    char **dids;
} did_vector_t;

typedef struct {
    xiot_cloud_msg_t cloud_msg;
    did_vector_t did_vector;
} _msg_internal_t;

#define XIOT_METHOD_RPC                     "urn:xiot:rpc"
#define XIOT_METHOD_PING                    "urn:xiot:ping"
#define XIOT_METHOD_BYEBYE                  "urn:xiot:bye-bye"
#define XIOT_METHOD_GET_PROP                "urn:xiot:get-properties"
#define XIOT_METHOD_SET_PROP                "urn:xiot:set-properties"
#define XIOT_METHOD_ACTION                  "urn:xiot:invoke-actions"
#define XIOT_METHOD_GET_CHILD               "urn:xiot:get-children"
#define XIOT_METHOD_GET_ACCESS_KEY          "urn:xiot:get-access-key"
#define XIOT_METHOD_SET_ACCESS_KEY          "urn:xiot:set-access-key"

#define XIOT_METHOD_START_TRANSMISSION      "urn:xiot:start-transmission"
#define XIOT_METHOD_TRANSMIT                "urn:xiot:transmit"
#define XIOT_METHOD_STOP_TRANSMISSION       "urn:xiot:stop-transmission"

#define XIOT_METHOD_GET_TIMESTAMP           "urn:xiot:get-timestamp"

#define TOPIC_DEVICE                        "urn:xiot:device"
#define TOPIC_OWNERSHIP                     "urn:xiot:ownership"
#define TOPIC_TRANSMISSION                  "urn:xiot:transmission"

#define TYPE_QUERY                          "query"
#define TYPE_RESULT                         "result"
#define TYPE_ERROR                          "error"
#define TYPE_CHILD_ADD                      "children-added"
#define TYPE_CHILD_REMOVE                   "children-removed"
#define TYPE_PROPERTIES_CHANGED             "properties-changed"
#define TYPE_PROPERTY_CHANGED               "property-changed"
#define TYPE_PROPERTIES_NOTIFY              "properties-notify"
#define TYPE_PROPERTY_NOTIFY                "property-notify"
#define TYPE_EVNT_OCCUR                     "event-occurred"
#define TYPE_SUMMARY_CHANGE                 "summary-changed"
#define TYPE_BIND                           "ownership-taken"
#define TYPE_UNBIND                         "ownership-disclaimed"
#define TYPE_SESSION_CREATED                "session-created"
#define TYPE_EXCEPTION                      "exception"

#define FIELD_IQ                            "iq"
#define FIELD_MESSAGE                       "message"
#define FIELD_ID                            "id"
#define FIELD_TYPE                          "type"
#define FIELD_METHOD                        "method"
#define FIELD_TIMESTAMP                     "timestamp"
#define FIELD_CONTENT                       "content"
#define FIELD_PAYLOAD                       "payload"
#define FIELD_TOPIC                         "topic"
#define FIELD_DID                           "did"
#define FIELD_PID                           "productId"
#define FIELD_MODEL_VERSION                 "productVersion"


#define FIELD_VALUE                         "value"

#define CJSON_PARSE_AND_CHECK(buf, len, check_type, fail_call) \
cJSON *root; \
do { \
    root = cJSON_ParseWithLengthOpts(buf, len, NULL, 0); \
    if (root == NULL || !check_type(root)) { \
        hal_log_warn("[%s:%d] cJSON parse fail\n", __func__, __LINE__); \
        fail_call; \
    } \
} while (0)

#define CJSON_GET_FIELD_AND_CHECK_TYPE(par, field, check_type, fail_call) \
cJSON *field; \
do { \
    field = cJSON_GetObjectItem(par, #field); \
    if (field == NULL || !check_type(field)) { \
        hal_log_warn("[%s:%d] field %s not find or type not match", __func__, __LINE__, #field); \
        fail_call; \
    } \
} while (0)

/**
 * @brief 判断cJSON数值节点是否为整数
 * 
 * @param item cJSON数值节点
 * @return int 1: 是整数，0: 是浮点数， -1: 不是数值类型
 */
int cJSON_IsInteger(const cJSON *item)
{
    if (!cJSON_IsNumber(item)) {
        return -1;
    }

    if (fabs(item->valuedouble) > INT32_MAX) {
        return 0;
    }

    if (fabs(item->valuedouble - (double)item->valueint) < DBL_EPSILON) {
        return 1;
    }

    return 0;
}

static void did_vector_release(did_vector_t *did_vector)
{
    for (int i = 0; i < did_vector->did_cnt; i++)
        free(did_vector->dids[i]);

    free(did_vector->dids);
}

static const char *did_get(did_vector_t *did_vector, const char *did, int did_len)
{
    for (int i = 0; i < did_vector->did_cnt; i++) {
        char *exist_did = did_vector->dids[i];
        if (strlen(exist_did) == did_len && !strncmp(did, exist_did, did_len))
            return exist_did;
    }

    char *new_did = (char *)malloc(did_len + 1);
    if (new_did == NULL) {
        hal_log_warn("malloc did(%d) fail", did_len + 1);
        return NULL;
    }

    memcpy(new_did, did, did_len);
    new_did[did_len] = 0;

    char **tmp_dids = (char **)realloc(did_vector->dids, (did_vector->did_cnt + 1) * sizeof(char *));
    if (tmp_dids == NULL) {
        free(new_did);
        hal_log_err("realloc did_vector to (%d) fail", did_vector->did_cnt + 1);
        return NULL;
    }

    tmp_dids[did_vector->did_cnt] = new_did;
    did_vector->dids = tmp_dids;
    did_vector->did_cnt ++;

    return new_did;
}

/**
 * @brief 解析 [start, end) 区间内的十进制无符号整数，写入 uint16_t
 *
 * 严格校验：拒绝空字段、正负号、前导空白、非数字字符及尾随垃圾，
 * 并检测溢出与目标类型(uint16_t)范围。
 *
 * @return int 0: 成功，-1: 格式非法
 */
static int parse_u16_field(const char *start, const char *end, uint16_t *out)
{
    /* 拒绝空字段，并要求首字符为数字(排除符号和前导空白) */
    if (start >= end || !isdigit((unsigned char)*start))
        return -1;

    errno = 0;
    char *endptr = NULL;
    unsigned long val = strtoul(start, &endptr, 10);

    /* 必须恰好消费到字段边界，不能有尾随垃圾 */
    if (endptr != end)
        return -1;

    /* 溢出 / 目标类型范围校验 */
    if (errno == ERANGE || val > UINT16_MAX)
        return -1;

    *out = (uint16_t)val;
    return 0;
}

static int propstr2info(const char *propstr, xiot_prop_info_t *info, did_vector_t *did_vector)
{
    const char *did_str_start = propstr;
    const char *did_str_end = strchr(did_str_start, '.');
    if (did_str_end == NULL)
        goto parse_fail;

    const char *siid_str_start = did_str_end + 1;
    const char *siid_str_end = strchr(siid_str_start, '.');
    if (siid_str_end == NULL)
        goto parse_fail;

    const char *piid_str_start = siid_str_end + 1;
    const char *piid_str_end = piid_str_start + strlen(piid_str_start);

    /* did must be non-empty */
    if (did_str_end == did_str_start)
        goto parse_fail;

    uint16_t siid, piid;
    if (parse_u16_field(siid_str_start, siid_str_end, &siid) != 0)
        goto parse_fail;
    if (parse_u16_field(piid_str_start, piid_str_end, &piid) != 0)
        goto parse_fail;

    /* resolve did last; treat allocation failure as a parse failure */
    const char *did = did_get(did_vector, did_str_start, did_str_end - did_str_start);
    if (did == NULL)
        goto parse_fail;

    info->siid = siid;
    info->piid = piid;
    info->did = did;

    return 0;

parse_fail:
    hal_log_err("propstr format error, want(did.siid.piid), real(%s)", propstr);
    return -1;
}

static int aidstr2info(const char *aidstr, xiot_action_info_t *info, did_vector_t *did_vector)
{
    const char *did_str_start = aidstr;
    const char *did_str_end = strchr(did_str_start, '.');
    if (did_str_end == NULL)
        goto parse_fail;

    const char *siid_str_start = did_str_end + 1;
    const char *siid_str_end = strchr(siid_str_start, '.');
    if (siid_str_end == NULL)
        goto parse_fail;

    const char *aiid_str_start = siid_str_end + 1;
    const char *aiid_str_end = aiid_str_start + strlen(aiid_str_start);

    /* did must be non-empty */
    if (did_str_end == did_str_start)
        goto parse_fail;

    uint16_t siid, aiid;
    if (parse_u16_field(siid_str_start, siid_str_end, &siid) != 0)
        goto parse_fail;
    if (parse_u16_field(aiid_str_start, aiid_str_end, &aiid) != 0)
        goto parse_fail;

    /* resolve did last; treat allocation failure as a parse failure */
    const char *did = did_get(did_vector, did_str_start, did_str_end - did_str_start);
    if (did == NULL)
        goto parse_fail;

    info->siid = siid;
    info->aiid = aiid;
    info->did = did;

    return 0;

parse_fail:
    hal_log_err("aidstr format error, want(did.siid.aiid), real(%s)", aidstr);
    return -1;
}

static int get_property_value(cJSON *value, xiot_prop_val_t *val, int has_combination)
{
    if (cJSON_IsBool(value)) {
        val->type = XIOT_PROPERTY_TYPE_BOOL;
        val->u = cJSON_IsTrue(value);
    } else if (cJSON_IsString(value)) {
        char *s = strdup(cJSON_GetStringValue(value));
        if (!s) {
            hal_log_err("strdup string val fail\r\n");
            return -1;
        }
        val->type = XIOT_PROPERTY_TYPE_STRING;
        val->s = s;
    } else if (cJSON_IsNumber(value)) {
        if (cJSON_IsInteger(value) == 1) {
            val->type = XIOT_PROPERTY_TYPE_INT32;
            val->i = value->valueint;
        } else {
            val->type = XIOT_PROPERTY_TYPE_NUMBER;
            val->f = cJSON_GetNumberValue(value);
        }
    } else if (cJSON_IsArray(value)) {
        if (!has_combination)
            return -1;

        xiot_props_t *props = (xiot_props_t *)calloc(1, sizeof(xiot_props_t));
        if (!props) {
            hal_log_err("malloc props fail\r\n");
            return -1;
        }

        int cnt = cJSON_GetArraySize(value);
        if (cnt > 0) {
            props->infos = (xiot_prop_info_t *)calloc(cnt, sizeof(xiot_prop_info_t));
            props->vals  = (xiot_prop_val_t *)calloc(cnt, sizeof(xiot_prop_val_t));
            if (!props->infos || !props->vals) {
                hal_log_err("malloc props infos/vals fail\r\n");
                goto fail;
            }
        }

        for (int i = 0; i < cnt; i++) {
            cJSON *p = cJSON_GetArrayItem(value, i);
            cJSON *piid = cJSON_GetObjectItem(p, "piid");
            cJSON *pVal = cJSON_GetObjectItem(p, "value");
            if (!piid || !cJSON_IsNumber(piid) || !pVal) {
                hal_log_err("combination val item(%d) piid or value err", i);
                goto fail;
            }
            xiot_prop_info_t *info = props->infos + i;
            xiot_prop_val_t *v = props->vals + i;
            info->piid = cJSON_GetNumberValue(piid);
            if (get_property_value(pVal, v, 0) != 0) {
                hal_log_err("combination val item(%d) get value err", i);
                goto fail;
            }
            props->prop_cnt ++;
        }

        /* commit only after the whole combination parsed successfully */
        val->type = XIOT_PROPERTY_TYPE_COMBINATION;
        val->p = props;
        return 0;

    fail:
        /* sub-items are parsed with has_combination=0, so they can only be
         * scalar/string values; release the strings parsed so far, then the
         * arrays and props itself. */
        for (int i = 0; i < props->prop_cnt; i++) {
            xiot_prop_val_t *v = props->vals + i;
            if (v->type == XIOT_PROPERTY_TYPE_STRING)
                free(v->s);
        }
        free(props->infos);
        free(props->vals);
        free(props);
        return -1;
    } else {
        return -1;
    }

    return 0;
}

static int _cjson_is_normal_value(cJSON *value)
{
    if (cJSON_IsObject(value))
        return 0;
    return 1;
}

static int read_prop_parse(cJSON *content, xiot_query_read_prop_params_t *read_prop, did_vector_t *did_vec)
{
    CJSON_GET_FIELD_AND_CHECK_TYPE(content, properties, cJSON_IsArray, return -1);
    int prop_cnt = cJSON_GetArraySize(properties);
    read_prop->info = (xiot_prop_info_t *)calloc(prop_cnt, sizeof(xiot_prop_info_t));
	if(!read_prop->info)
	{
		hal_log_err("malloc read_prop->info fail\r\n");
		return -1;
	}	
    for (int i = 0; i < prop_cnt; i++) {
        cJSON *property = cJSON_GetArrayItem(properties, i);
        if (!cJSON_IsString(property)) {
            hal_log_err("read properties array not string type");
            return -1;
        }
        int ret = propstr2info(cJSON_GetStringValue(property), read_prop->info + i, did_vec);
        if (ret != 0) {
            hal_log_err("get prop info fail");
            return ret;
        }
        read_prop->prop_cnt ++;
    }
    return 0;
}

static int write_prop_parse(cJSON *content, xiot_query_write_prop_params_t *write_prop, did_vector_t *did_vec)
{
    CJSON_GET_FIELD_AND_CHECK_TYPE(content, properties, cJSON_IsArray, return -1);
    int prop_cnt = cJSON_GetArraySize(properties);
    write_prop->info = (xiot_prop_info_t *)calloc(prop_cnt, sizeof(xiot_prop_info_t));
	if(!write_prop->info)
	{
		hal_log_err("malloc write_prop->info fail\r\n");
		return -1;
	}		
    write_prop->vals = (xiot_prop_val_t *)calloc(prop_cnt, sizeof(xiot_prop_val_t));
	if(!write_prop->vals)
	{
		hal_log_err("malloc write_prop->info fail\r\n");
		return -1;
	}		
    for (int i = 0; i < prop_cnt; i++) {
        cJSON *property = cJSON_GetArrayItem(properties, i);
        if (!cJSON_IsObject(property)) {
            hal_log_err("read properties array not object type");
            return -1;
        }
        CJSON_GET_FIELD_AND_CHECK_TYPE(property, pid, cJSON_IsString, return -1);
        CJSON_GET_FIELD_AND_CHECK_TYPE(property, value, _cjson_is_normal_value, return -1);
        int ret = propstr2info(cJSON_GetStringValue(pid), write_prop->info + i, did_vec);
        if (ret != 0) {
            hal_log_err("get prop info fail");
            return ret;
        }
        ret = get_property_value(value, write_prop->vals + i, 1);
        if (ret != 0) {
            hal_log_err("get property value fail");
            return ret;
        }
        write_prop->prop_cnt ++;
    }
    return 0;
}

static int property_values_parse(cJSON *values, xiot_prop_arg_t *args)
{
    int value_cnt = cJSON_GetArraySize(values);
    args->vals = (xiot_prop_val_t *)calloc(value_cnt, sizeof(xiot_prop_val_t));
	if(!args->vals)
	{
		hal_log_err("malloc args->vals fail\r\n");
		return -1;
	}		
    for (int i = 0; i < value_cnt; i++) {
        cJSON *value = cJSON_GetArrayItem(values, i);
        if (get_property_value(value, args->vals + i, 1) != 0) {
            hal_log_err("get property value fail");
            free(args->vals);
            return -1;
        }
        args->val_cnt ++;
    }
    return 0;
}

static int action_in_params_parse(cJSON *in, xiot_action_t *action)
{
    int arg_cnt = cJSON_GetArraySize(in);
    action->args = (xiot_prop_arg_t *)calloc(arg_cnt, sizeof(xiot_prop_arg_t));
	if(!action->args)
	{
		hal_log_err("malloc action->args fail\r\n");
		return -1;
	}

    for (int i = 0; i < arg_cnt; i++) {
        cJSON *param = cJSON_GetArrayItem(in, i);
        if (!cJSON_IsObject(param)) {
            hal_log_err("read in array not object type");
            return -1;
        }

        CJSON_GET_FIELD_AND_CHECK_TYPE(param, piid, cJSON_IsNumber, return -1);
        CJSON_GET_FIELD_AND_CHECK_TYPE(param, values, cJSON_IsArray, return -1);
        action->args[i].info.piid = cJSON_GetNumberValue(piid);
        if (property_values_parse(values, action->args + i) != 0) {
            hal_log_err("parse action values fail");
            return -1;
        }
        action->arg_cnt ++;
    }

    return 0;
}

static int action_parse(cJSON *content, xiot_query_action_params_t *action_invoke, did_vector_t *did_vector)
{
    CJSON_GET_FIELD_AND_CHECK_TYPE(content, actions, cJSON_IsArray, return -1);
    int action_cnt = cJSON_GetArraySize(actions);
    action_invoke->actions = (xiot_action_t *)calloc(action_cnt, sizeof(xiot_action_t));
	if(!action_invoke->actions)
	{
		hal_log_err("malloc action_invoke->actions fail\r\n");
		return -1;
	}

    for (int i = 0; i < action_cnt; i++) {
        cJSON *action = cJSON_GetArrayItem(actions, i);
        if (!cJSON_IsObject(action)) {
            hal_log_err("read actions array not object type");
            return -1;
        }
        CJSON_GET_FIELD_AND_CHECK_TYPE(action, aid, cJSON_IsString, return -1);
        int ret = aidstr2info(cJSON_GetStringValue(aid), &action_invoke->actions[i].info, did_vector);
        if (ret != 0) {
            hal_log_err("parse action[%d] aid(%s) fail", i, cJSON_GetStringValue(aid));
            return -1;
        }
        cJSON *in = cJSON_GetObjectItem(action, "in");
        if (in) {
            if (!cJSON_IsArray(in)) {
                hal_log_err("find filed in but type not array");
                return -1;
            }
            ret = action_in_params_parse(in, action_invoke->actions + i);
            if (ret != 0) {
                hal_log_err("parse action[%d] params fail", i);
                return -1;
            }
        }
        action_invoke->action_cnt ++;
    }

    return 0;
}

static int read_child_parse(cJSON *content, xiot_query_child_params_t *query_child)
{
    CJSON_GET_FIELD_AND_CHECK_TYPE(content, did, cJSON_IsString, return -1);
    query_child->parent_did = strdup(cJSON_GetStringValue(did));
    return 0;
}

static int result_get_access_key_parse(cJSON *content, xiot_result_get_access_key_t *get_key)
{
    CJSON_GET_FIELD_AND_CHECK_TYPE(content, key, cJSON_IsString, return -1);
    get_key->access_key = strdup(cJSON_GetStringValue(key));
    return 0;
}

static int result_get_timestamp_parse(cJSON *content, xiot_result_get_timestamp_t *get_timestamp)
{
    CJSON_GET_FIELD_AND_CHECK_TYPE(content, receive, cJSON_IsString, return -1);
    CJSON_GET_FIELD_AND_CHECK_TYPE(content, transmit, cJSON_IsString, return -1);
    get_timestamp->receive = strdup(cJSON_GetStringValue(receive));
    get_timestamp->transmit = strdup(cJSON_GetStringValue(transmit));
    return 0;
}

static int rpc_parse(cJSON *content, xiot_query_rpc_params_t *rpc)
{
    CJSON_GET_FIELD_AND_CHECK_TYPE(content, did, cJSON_IsString, return -1);
    CJSON_GET_FIELD_AND_CHECK_TYPE(content, data, cJSON_IsObject, return -1);
    rpc->did = strdup(cJSON_GetStringValue(did));
    rpc->data = cJSON_Duplicate(data, 1);
    return 0;
}

static int iq_parse_content(cJSON *content, xiot_cloud_msg_t *msg, did_vector_t *did_vector)
{
    switch(msg->type) {
    case XIOT_MSG_TYPE_IQ_RESULT_PING:
    case XIOT_MSG_TYPE_IQ_QUERT_PING:
    case XIOT_MSG_TYPE_IO_QUERY_BYEBYE:
    case XIOT_MSG_TYPE_IQ_RESULT_BYEBYE:
    case XIOT_MSG_TYPE_IQ_RESULT_SET_ACCESS_KEY:
    case XIOT_MSG_TYPE_IQ_RESULT_START_TRANSMISSION:
    case XIOT_MSG_TYPE_IQ_RESULT_TRANSMIT:
    case XIOT_MSG_TYPE_IQ_RESULT_STOP_TRANSMISSION:
    case XIOT_MSG_TYPE_IQ_ERROR:
        return 0;
    }

    if (content == NULL)
        return -1;

    switch (msg->type) {
    case XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP:
        return write_prop_parse(content, &msg->write_prop, did_vector);
    case XIOT_MSG_TYPE_IQ_QUERY_READ_PROP:
        return read_prop_parse(content, &msg->read_prop, did_vector);
    case XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS:
        return action_parse(content, &msg->action_invoke, did_vector);
    case XIOT_MSG_TYPE_IQ_QUERY_READ_CHILDS:
        return read_child_parse(content, &msg->query_child);
    case XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY:
        return result_get_access_key_parse(content, &msg->get_key);
    case XIOT_MSG_TYPE_IQ_RESULT_GET_TIMESTAMP:
        return result_get_timestamp_parse(content, &msg->get_timestamp);
    case XIOT_MSG_TYPE_IO_QUERY_RPC:
        return rpc_parse(content, &msg->rpc);
    }

    return -1;
}

static int iq_get_query_msg_type(cJSON *method)
{
    const char *str = cJSON_GetStringValue(method);
    if (!strcmp(str, XIOT_METHOD_GET_PROP))
        return XIOT_MSG_TYPE_IQ_QUERY_READ_PROP;
    if (!strcmp(str, XIOT_METHOD_SET_PROP))
        return XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP;
    if (!strcmp(str, XIOT_METHOD_ACTION))
        return XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS;
    if (!strcmp(str, XIOT_METHOD_GET_CHILD))
        return XIOT_MSG_TYPE_IQ_QUERY_READ_CHILDS;
    if (!strcmp(str, XIOT_METHOD_BYEBYE))
        return XIOT_MSG_TYPE_IO_QUERY_BYEBYE;
    if (!strcmp(str, XIOT_METHOD_PING))
        return XIOT_MSG_TYPE_IQ_QUERT_PING;
    if (!strcmp(str, XIOT_METHOD_RPC))
        return XIOT_MSG_TYPE_IO_QUERY_RPC;

    return XIOT_MSG_TYPE_ERROR;
}

static int iq_get_result_type(cJSON *method)
{
    const char *str = cJSON_GetStringValue(method);
    if (!strcmp(str, XIOT_METHOD_GET_ACCESS_KEY))
        return XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY;
    if (!strcmp(str, XIOT_METHOD_SET_ACCESS_KEY))
        return XIOT_MSG_TYPE_IQ_RESULT_SET_ACCESS_KEY;
    if (!strcmp(str, XIOT_METHOD_BYEBYE))
        return XIOT_MSG_TYPE_IQ_RESULT_BYEBYE;
    if (!strcmp(str, XIOT_METHOD_PING))
        return XIOT_MSG_TYPE_IQ_RESULT_PING;
    if (!strcmp(str, XIOT_METHOD_START_TRANSMISSION))
        return XIOT_MSG_TYPE_IQ_RESULT_START_TRANSMISSION;
    if (!strcmp(str, XIOT_METHOD_TRANSMIT))
        return XIOT_MSG_TYPE_IQ_RESULT_TRANSMIT;
    if (!strcmp(str, XIOT_METHOD_STOP_TRANSMISSION))
        return XIOT_MSG_TYPE_IQ_RESULT_STOP_TRANSMISSION;
    if (!strcmp(str, XIOT_METHOD_GET_TIMESTAMP))
        return XIOT_MSG_TYPE_IQ_RESULT_GET_TIMESTAMP;

    return XIOT_MSG_TYPE_ERROR;
}

static int iq_parse(cJSON *iq, _msg_internal_t *msg)
{
    CJSON_GET_FIELD_AND_CHECK_TYPE(iq, id, cJSON_IsString, return -1);
    CJSON_GET_FIELD_AND_CHECK_TYPE(iq, type, cJSON_IsString, return -1);
    // CJSON_GET_FIELD_AND_CHECK_TYPE(iq, method, cJSON_IsString, return -1);

    cJSON *content = cJSON_GetObjectItem(iq, FIELD_CONTENT);
    if (content && !cJSON_IsObject(content)) {
        hal_log_err("find field(%s), but type not object", FIELD_CONTENT);
        return -1;
    }

    if (!strcmp(cJSON_GetStringValue(type), TYPE_QUERY)) {
        CJSON_GET_FIELD_AND_CHECK_TYPE(iq, method, cJSON_IsString, return -1);
        msg->cloud_msg.type = iq_get_query_msg_type(method);
    } else if (!strcmp(cJSON_GetStringValue(type), TYPE_RESULT)) {
        CJSON_GET_FIELD_AND_CHECK_TYPE(iq, method, cJSON_IsString, return -1);
        msg->cloud_msg.type = iq_get_result_type(method);
    } else if (!strcmp(cJSON_GetStringValue(type), TYPE_ERROR)) {
        msg->cloud_msg.type = XIOT_MSG_TYPE_IQ_ERROR;
    } else {
        hal_log_err("iq type(%s) error", cJSON_GetStringValue(type));
        return -1;
    }

    if (msg->cloud_msg.type == XIOT_MSG_TYPE_ERROR) {
        CJSON_GET_FIELD_AND_CHECK_TYPE(iq, method, cJSON_IsString, return -1);
        hal_log_err("iq type.method(%s.%s) err", cJSON_GetStringValue(type), cJSON_GetStringValue(method));
        return -1;
    }

    msg->cloud_msg.id = strdup(cJSON_GetStringValue(id));
    return iq_parse_content(content, &msg->cloud_msg, &msg->did_vector);
}

static int message_parse_payload(cJSON *payload, xiot_message_bind_info_t *info)
{
    CJSON_GET_FIELD_AND_CHECK_TYPE(payload, appId, cJSON_IsString, return -1);
    CJSON_GET_FIELD_AND_CHECK_TYPE(payload, ownerId, cJSON_IsString, return -1);
    CJSON_GET_FIELD_AND_CHECK_TYPE(payload, did, cJSON_IsString, return -1);

    info->appId = strdup(cJSON_GetStringValue(appId));
    info->ownerId = strdup(cJSON_GetStringValue(ownerId));
    info->did = strdup(cJSON_GetStringValue(did));

    return 0;
}

static int message_parse(cJSON *message, _msg_internal_t *msg)
{
    CJSON_GET_FIELD_AND_CHECK_TYPE(message, id, cJSON_IsString, return -1);
    CJSON_GET_FIELD_AND_CHECK_TYPE(message, topic, cJSON_IsString, return -1);
    CJSON_GET_FIELD_AND_CHECK_TYPE(message, type, cJSON_IsString, return -1);
    CJSON_GET_FIELD_AND_CHECK_TYPE(message, payload, cJSON_IsObject, return -1);

    if (!strcmp(cJSON_GetStringValue(topic), TOPIC_OWNERSHIP)) {
        hal_log_info("want topic(%s), real(%s)", TOPIC_OWNERSHIP, cJSON_GetStringValue(topic));
    }
    if (!strcmp(cJSON_GetStringValue(topic), TOPIC_TRANSMISSION)) {
        
        hal_log_info("want topic(%s), real(%s)", TOPIC_TRANSMISSION, cJSON_GetStringValue(topic));
        if (!strcmp(cJSON_GetStringValue(type), TYPE_SESSION_CREATED)) {
            CJSON_GET_FIELD_AND_CHECK_TYPE(payload, sessionId, cJSON_IsString, return -1);
            hal_log_info("session-created success, sessionId:%s", cJSON_GetStringValue(sessionId));
        } else if (!strcmp(cJSON_GetStringValue(type), TYPE_EXCEPTION)) {
            CJSON_GET_FIELD_AND_CHECK_TYPE(payload, exception, cJSON_IsString, return -1);
            CJSON_GET_FIELD_AND_CHECK_TYPE(payload, sessionId, cJSON_IsString, return -1);
            hal_log_err("sessionId: %s, exception: %s", cJSON_GetStringValue(sessionId), cJSON_GetStringValue(exception));
        }
        return 0;
    }

    if (!strcmp(TYPE_CHILD_ADD, cJSON_GetStringValue(type))) {
        msg->cloud_msg.type = XIOT_MSG_TYPE_MESSAGE_CHILDREN_ADDED;
    } else if (!strcmp(TYPE_CHILD_REMOVE, cJSON_GetStringValue(type))) {
        msg->cloud_msg.type = XIOT_MSG_TYPE_MESSAGE_CHILDREN_REMOVED;
    } else if (!strcmp(TYPE_PROPERTIES_CHANGED, cJSON_GetStringValue(type))) {
        msg->cloud_msg.type = XIOT_MSG_TYPE_MESSAGE_PROPERTIES_CHANGED;
    } else if (!strcmp(TYPE_EVNT_OCCUR, cJSON_GetStringValue(type))) {
        msg->cloud_msg.type = XIOT_MSG_TYPE_MESSAGE_EVENT_OCCURRED;
    } else if (!strcmp(TYPE_SUMMARY_CHANGE, cJSON_GetStringValue(type))) {
        msg->cloud_msg.type = XIOT_MSG_TYPE_MESSAGE_SUMMARY_CHANGED;
    } else if (!strcmp(TYPE_BIND, cJSON_GetStringValue(type))) {
        msg->cloud_msg.type = XIOT_MSG_TYPE_MESSAGE_DEV_BIND;
    } else if (!strcmp(TYPE_UNBIND, cJSON_GetStringValue(type))) {
        msg->cloud_msg.type = XIOT_MSG_TYPE_MESSAGE_DEV_UNBIND;
    } else {
        hal_log_err("message type(%s) error", cJSON_GetStringValue(type));
        return -1;
    }

    msg->cloud_msg.id = strdup(cJSON_GetStringValue(id));

    return message_parse_payload(payload, &msg->cloud_msg.dev_bind_unbind);
}

static inline void property_val_release(xiot_prop_val_t *val)
{
    if (val->type == XIOT_PROPERTY_TYPE_COMBINATION) {
        xiot_props_t *p = val->p;
        for (int i = 0; i < p->prop_cnt; i++) {
            xiot_prop_val_t *v = p->vals + i;
            property_val_release(v);
        }
        free(p->infos); p->infos = NULL;
        free(p->vals); p->vals = NULL;
        free(p); val->p = NULL;
        return;
    }

    if (val->type == XIOT_PROPERTY_TYPE_STRING) {
        free(val->s);
        val->s = NULL;
    }
}

static inline void property_val_array_free(xiot_prop_val_t vals[], int cnt)
{
    for (int i = 0; i < cnt; i++)
        property_val_release(vals + i);

    free(vals); vals = NULL;
}

static inline void action_release(xiot_action_t *action)
{
    for (int i = 0; i < action->arg_cnt; i++)
        property_val_array_free(action->args[i].vals, action->args[i].val_cnt);

    free(action->args);
    action->args = NULL;
}

static inline void action_array_free(xiot_action_t actions[], int cnt)
{
    for (int i = 0; i < cnt; i++)
        action_release(actions + i);

    free(actions);
}

void xiot_action_result_release(xiot_action_result_t *result)
{
    if (!result) return;
    xiot_prop_arg_t *args = result->action.args;
    int arg_cnt = result->action.arg_cnt;
    for (int i = 0; i < arg_cnt; i++) {
        xiot_prop_arg_t *arg = args + i;
        for (int j = 0; arg && j < arg->val_cnt; j++) {
            xiot_prop_val_t *val = arg->vals + j;
            property_val_release(val);
        }
        free(arg->vals);
        arg->vals = NULL;
    }
    free(args);
    result->action.args = NULL;
}

void xiot_cloud_msg_free(xiot_cloud_msg_t *msg)
{
    free(msg->id);
    switch(msg->type) {
    case XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP:
        property_val_array_free(msg->write_prop.vals, msg->write_prop.prop_cnt);
        free(msg->write_prop.info);
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_READ_PROP:
        free(msg->read_prop.info);
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS:
        action_array_free(msg->action_invoke.actions, msg->action_invoke.action_cnt);
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_READ_CHILDS:
        free(msg->query_child.parent_did);
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY:
        free(msg->get_key.access_key);
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_GET_TIMESTAMP:
        free(msg->get_timestamp.receive);
        free(msg->get_timestamp.transmit);
        break;
    case XIOT_MSG_TYPE_MESSAGE_DEV_BIND:
    case XIOT_MSG_TYPE_MESSAGE_DEV_UNBIND:
        free(msg->dev_bind_unbind.appId);
        free(msg->dev_bind_unbind.ownerId);
        free(msg->dev_bind_unbind.did);
        break;
    case XIOT_MSG_TYPE_IO_QUERY_RPC:
        free(msg->rpc.did);
        cJSON_Delete(msg->rpc.data);
        break;
    }

    _msg_internal_t *_msg = (_msg_internal_t *)msg;
    did_vector_release(&_msg->did_vector);

    free(msg);
}

xiot_cloud_msg_t *xiot_cloud_msg_parse(const char *msg, int len)
{
    CJSON_PARSE_AND_CHECK(msg, len, cJSON_IsObject, return NULL);

    cJSON *iq = cJSON_GetObjectItem(root, FIELD_IQ);
    if (iq && !cJSON_IsObject(iq))  {
        hal_log_err("find field(%s), but type not object", FIELD_IQ);
        goto parse_fail;
    }
    cJSON *message = cJSON_GetObjectItem(root, FIELD_MESSAGE);
    if (message && !cJSON_IsObject(message)) {
        hal_log_err("find field(%s), but type not object", FIELD_MESSAGE);
        goto parse_fail;
    }

    if ((!iq && !message) || (iq && message)) {
        hal_log_err("find field(%s) and field(%s) together", FIELD_IQ, FIELD_MESSAGE);
        goto parse_fail;
    }

    int ret = -1;
    _msg_internal_t *_msg = (_msg_internal_t *)calloc(1, sizeof(_msg_internal_t));
	if(!_msg)
	{
		hal_log_err("malloc _msg fail\r\n");
		goto parse_fail;
	}	
    if (message) {
        ret = message_parse(message, _msg);
    } else {
        ret = iq_parse(iq, _msg);
    }

    cJSON_Delete(root);

    if (ret != 0) {
        xiot_cloud_msg_free((xiot_cloud_msg_t *)_msg);
        return NULL;
    }

    return (xiot_cloud_msg_t *)_msg;

parse_fail:
    cJSON_Delete(root);
    return NULL;
}


static cJSON *property_value_create(xiot_prop_val_t *val);
static void property_value_add(cJSON *property, xiot_prop_val_t *val)
{
    switch (val->type) {
    case XIOT_PROPERTY_TYPE_BOOL:
        cJSON_AddBoolToObject(property, FIELD_VALUE, val->u);
        break;
    case XIOT_PROPERTY_TYPE_UINT8:
    case XIOT_PROPERTY_TYPE_UINT16:
    case XIOT_PROPERTY_TYPE_UINT32:
        cJSON_AddNumberToObject(property, FIELD_VALUE, val->u);
        break;
    case XIOT_PROPERTY_TYPE_INT8:
    case XIOT_PROPERTY_TYPE_INT16:
    case XIOT_PROPERTY_TYPE_INT32:
        cJSON_AddNumberToObject(property, FIELD_VALUE, val->i);
        break;
    case XIOT_PROPERTY_TYPE_FLOAT:
    case XIOT_PROPERTY_TYPE_NUMBER:
        cJSON_AddNumberToObject(property, FIELD_VALUE, val->f);
        break;
    case XIOT_PROPERTY_TYPE_STRING:
        cJSON_AddStringToObject(property, FIELD_VALUE, val->s);
        break;
    case XIOT_PROPERTY_TYPE_COMBINATION:
        cJSON_AddItemToObject(property, FIELD_VALUE, property_value_create(val));
        break;
    default:
        break;
    }
}


static cJSON *combination_value_create(xiot_props_t *p)
{
    cJSON *par = cJSON_CreateArray();
    for (int i = 0; i < p->prop_cnt; i ++) {
        xiot_prop_val_t *val = p->vals + i;
        xiot_prop_info_t *info = p->infos + i;
        cJSON *obj = cJSON_CreateObject();
        cJSON_AddNumberToObject(obj, "piid", info->piid);
        cJSON_AddItemToObject(obj, "value", property_value_create(val));
        cJSON_AddItemToArray(par, obj);
    }
    return par;
}

static cJSON *property_value_create(xiot_prop_val_t *val)
{
    switch (val->type) {
    case XIOT_PROPERTY_TYPE_BOOL:
        return cJSON_CreateBool(val->u);
    case XIOT_PROPERTY_TYPE_UINT8:
    case XIOT_PROPERTY_TYPE_UINT16:
    case XIOT_PROPERTY_TYPE_UINT32:
        return cJSON_CreateNumber(val->u);
    case XIOT_PROPERTY_TYPE_INT8:
    case XIOT_PROPERTY_TYPE_INT16:
    case XIOT_PROPERTY_TYPE_INT32:
        return cJSON_CreateNumber(val->i);
    case XIOT_PROPERTY_TYPE_FLOAT:
    case XIOT_PROPERTY_TYPE_NUMBER:
        return cJSON_CreateNumber(val->f);
    case XIOT_PROPERTY_TYPE_STRING:
        return cJSON_CreateString(val->s);
    case XIOT_PROPERTY_TYPE_COMBINATION:
        return combination_value_create(val->p);
    }

    return NULL;
}

static cJSON *property_args_obj_create(const xiot_prop_arg_t *arg)
{
    cJSON *property = cJSON_CreateObject();
    cJSON_AddNumberToObject(property, "piid", arg->info.piid);
    cJSON *values = cJSON_AddArrayToObject(property, "values");
    for (int i = 0; i < arg->val_cnt; i++) {
        cJSON_AddItemToArray(values, property_value_create(arg->vals + i));
    }

    return property;
}

cJSON *xiot_property_change_message_create(const char *id, xiot_prop_info_t infos[], xiot_prop_val_t vals[], int prop_cnt)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *message = cJSON_AddObjectToObject(root, FIELD_MESSAGE);
    cJSON_AddStringToObject(message, FIELD_ID, id);
    cJSON_AddStringToObject(message, FIELD_TOPIC, TOPIC_DEVICE);
    cJSON_AddStringToObject(message, FIELD_TYPE, TYPE_PROPERTIES_CHANGED);
    cJSON *payload = cJSON_AddObjectToObject(message, FIELD_PAYLOAD);
    cJSON *properties = cJSON_AddArrayToObject(payload, "properties");
    cJSON_AddNumberToObject(payload, FIELD_TIMESTAMP, time(NULL));

    for (int i = 0; i < prop_cnt; i++) {
        cJSON *property = cJSON_CreateObject();
        cJSON_AddItemToArray(properties, property);

        char pid[256];
        snprintf(pid, sizeof(pid), "%s.%d.%d", infos[i].did, infos[i].siid, infos[i].piid);
        cJSON_AddStringToObject(property, "pid", pid);
        property_value_add(property, vals + i);
    }

    return root;
}

cJSON *xiot_property_notify_message_create(const char *id, xiot_prop_info_t infos[], xiot_prop_val_t vals[], int prop_cnt)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *message = cJSON_AddObjectToObject(root, FIELD_MESSAGE);
    cJSON_AddStringToObject(message, FIELD_ID, id);
    cJSON_AddStringToObject(message, FIELD_TOPIC, TOPIC_DEVICE);
    cJSON_AddStringToObject(message, FIELD_TYPE, TYPE_PROPERTIES_NOTIFY);
    cJSON *payload = cJSON_AddObjectToObject(message, FIELD_PAYLOAD);
    cJSON *properties = cJSON_AddArrayToObject(payload, "properties");
    cJSON_AddNumberToObject(payload, FIELD_TIMESTAMP, time(NULL));

    for (int i = 0; i < prop_cnt; i++) {
        cJSON *property = cJSON_CreateObject();
        cJSON_AddItemToArray(properties, property);

        char pid[256];
        snprintf(pid, sizeof(pid), "%s.%d.%d", infos[i].did, infos[i].siid, infos[i].piid);
        cJSON_AddStringToObject(property, "pid", pid);
        property_value_add(property, vals + i);
    }

    return root;
}

cJSON *xiot_event_occurred_message_create(const char *id, const char *did, uint16_t siid, uint16_t eiid, const xiot_prop_arg_t args[], int args_cnt)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *message = cJSON_AddObjectToObject(root, FIELD_MESSAGE);
    cJSON_AddStringToObject(message, FIELD_ID, id);
    cJSON_AddStringToObject(message, FIELD_TOPIC, TOPIC_DEVICE);
    cJSON_AddStringToObject(message, FIELD_TYPE, TYPE_EVNT_OCCUR);
    cJSON *payload = cJSON_AddObjectToObject(message, FIELD_PAYLOAD);
    cJSON *event = cJSON_AddObjectToObject(payload, "event");
    cJSON_AddNumberToObject(payload, FIELD_TIMESTAMP, time(NULL));
    {
        char eid[256];
        snprintf(eid, sizeof(eid), "%s.%d.%d", did, siid, eiid);
        cJSON_AddStringToObject(event, "eid", eid);
        cJSON_AddStringToObject(event, "oid", "");
    }
    cJSON *arguments = cJSON_AddArrayToObject(event, "arguments");

    for (int i = 0; i < args_cnt; i++) {
        cJSON *property = property_args_obj_create(args + i);
        cJSON_AddItemToArray(arguments, property);
    }

    return root;
}

cJSON *xiot_summary_change_message_create(const char *id, xiot_dev_summary_t *dev_summary)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *message = cJSON_AddObjectToObject(root, FIELD_MESSAGE);
    cJSON_AddStringToObject(message, FIELD_ID, id);
    cJSON_AddStringToObject(message, FIELD_TOPIC, TOPIC_DEVICE);
    cJSON_AddStringToObject(message, FIELD_TYPE, TYPE_SUMMARY_CHANGE);
    cJSON *payload = cJSON_AddObjectToObject(message, FIELD_PAYLOAD);
    cJSON_AddStringToObject(payload, FIELD_DID, dev_summary->did);
    cJSON *summary = cJSON_AddObjectToObject(payload, "summary");
    cJSON_AddNumberToObject(payload, FIELD_TIMESTAMP, time(NULL));

    if (dev_summary->dev_type != NULL) {
        cJSON_AddStringToObject(summary, FIELD_TYPE, dev_summary->dev_type);
    } else {
        cJSON_AddNumberToObject(summary, FIELD_PID, dev_summary->pid);
        cJSON_AddNumberToObject(summary, FIELD_MODEL_VERSION, dev_summary->feature_version);
    }
    
    cJSON_AddBoolToObject(summary, "online", dev_summary->online);
    cJSON_AddStringToObject(summary, "protocol", dev_summary->protocol);
    cJSON_AddStringToObject(summary, "parentId", dev_summary->parentId);

    return root;
}

cJSON *xiot_child_add_message_create(const char *id, const char *parent_did, xiot_dev_summary_t dev_summary[], int dev_summary_cnt)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *message = cJSON_AddObjectToObject(root, FIELD_MESSAGE);
    cJSON_AddStringToObject(message, FIELD_ID, id);
    cJSON_AddStringToObject(message, FIELD_TOPIC, TOPIC_DEVICE);
    cJSON_AddStringToObject(message, FIELD_TYPE, TYPE_CHILD_ADD);
    cJSON *payload = cJSON_AddObjectToObject(message, FIELD_PAYLOAD);
    cJSON_AddStringToObject(payload, FIELD_DID, parent_did);
    cJSON *children = cJSON_AddArrayToObject(payload, "children");
    cJSON_AddNumberToObject(payload, FIELD_TIMESTAMP, time(NULL));

    for (int i = 0; i < dev_summary_cnt; i ++) {
        cJSON *child = cJSON_CreateObject();
        cJSON_AddItemToArray(children, child);

        cJSON_AddStringToObject(child, FIELD_DID, dev_summary[i].did);
        cJSON *summary = cJSON_AddObjectToObject(child, "summary");
        if (dev_summary[i].dev_type != NULL) {
            cJSON_AddStringToObject(summary, FIELD_TYPE, dev_summary[i].dev_type);
        } else {
            cJSON_AddNumberToObject(summary, FIELD_PID, dev_summary[i].pid);
            cJSON_AddNumberToObject(summary, FIELD_MODEL_VERSION, dev_summary[i].feature_version);
        }
        cJSON_AddBoolToObject(summary, "online", dev_summary[i].online);
        cJSON_AddStringToObject(summary, "protocol", dev_summary[i].protocol);
        cJSON_AddStringToObject(summary, "parentId", dev_summary[i].parentId);
    }

    return root;
}

cJSON *xiot_child_remove_message_create(const char *id, const char *parent_did, const char *dev_did[], int dev_cnt)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *message = cJSON_AddObjectToObject(root, FIELD_MESSAGE);
    cJSON_AddStringToObject(message, FIELD_ID, id);
    cJSON_AddStringToObject(message, FIELD_TOPIC, TOPIC_DEVICE);
    cJSON_AddStringToObject(message, FIELD_TYPE, TYPE_CHILD_REMOVE);
    cJSON *payload = cJSON_AddObjectToObject(message, FIELD_PAYLOAD);
    cJSON_AddStringToObject(payload, FIELD_DID, parent_did);
    cJSON *children = cJSON_AddArrayToObject(payload, "children");
    cJSON_AddNumberToObject(payload, FIELD_TIMESTAMP, time(NULL));

    for (int i = 0; i < dev_cnt; i ++) {
        cJSON *dev = cJSON_CreateString(dev_did[i]);
        cJSON_AddItemToArray(children, dev);
    }

    return root;
}

cJSON *xiot_action_result_iq_create(const char *id, xiot_action_result_t result[], int result_cnt)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *iq = cJSON_AddObjectToObject(root, FIELD_IQ);
    cJSON_AddStringToObject(iq, FIELD_ID, id);
    cJSON_AddStringToObject(iq, FIELD_TYPE, TYPE_RESULT);
    cJSON_AddStringToObject(iq, FIELD_METHOD, XIOT_METHOD_ACTION);
    cJSON *content = cJSON_AddObjectToObject(iq, FIELD_CONTENT);
    cJSON *actions = cJSON_AddArrayToObject(content, "actions");
    for (int i = 0; i < result_cnt; i++) {
        cJSON *action = cJSON_CreateObject();
        cJSON_AddItemToArray(actions, action);

        char aid[256];
        snprintf(aid, sizeof(aid), "%s.%d.%d", result[i].action.info.did, result[i].action.info.siid, result[i].action.info.aiid);
        cJSON_AddStringToObject(action, "aid", aid);
        cJSON_AddNumberToObject(action, "status", result[i].status);
        if (result[i].description)
            cJSON_AddStringToObject(action, "description", result[i].description);

        cJSON *out = cJSON_AddArrayToObject(action, "out");
        for (int j = 0; j < result[i].action.arg_cnt; j++) {
            cJSON *property = property_args_obj_create(result[i].action.args + j);
            cJSON_AddItemToArray(out, property);
        }
    }

    return root;
}

cJSON *xiot_property_write_result_iq_create(const char *id, xiot_prop_info_t info[], xiot_prop_result_t result[], int prop_cnt)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *iq = cJSON_AddObjectToObject(root, FIELD_IQ);
    cJSON_AddStringToObject(iq, FIELD_ID, id);
    cJSON_AddStringToObject(iq, FIELD_TYPE, TYPE_RESULT);
    cJSON_AddStringToObject(iq, FIELD_METHOD, XIOT_METHOD_SET_PROP);
    cJSON *content = cJSON_AddObjectToObject(iq, FIELD_CONTENT);
    cJSON *properties = cJSON_AddArrayToObject(content, "properties");
    for (int i = 0; i < prop_cnt; i++) {
        cJSON *property = cJSON_CreateObject();
        cJSON_AddItemToArray(properties, property);

        char pid[256];
        snprintf(pid, sizeof(pid), "%s.%d.%d", info[i].did, info[i].siid, info[i].piid);
        cJSON_AddStringToObject(property, "pid", pid);
        cJSON_AddNumberToObject(property, "status", result[i].status);
        if (result[i].description)
            cJSON_AddStringToObject(property, "description", result[i].description);
    }

    return root;
}

cJSON *xiot_property_read_result_iq_create(const char *id, xiot_prop_info_t info[], xiot_prop_result_t result[], int prop_cnt)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *iq = cJSON_AddObjectToObject(root, FIELD_IQ);
    cJSON_AddStringToObject(iq, FIELD_ID, id);
    cJSON_AddStringToObject(iq, FIELD_TYPE, TYPE_RESULT);
    cJSON_AddStringToObject(iq, FIELD_METHOD, XIOT_METHOD_GET_PROP);
    cJSON *content = cJSON_AddObjectToObject(iq, FIELD_CONTENT);
    cJSON *properties = cJSON_AddArrayToObject(content, "properties");
    for (int i = 0; i < prop_cnt; i++) {
        cJSON *property = cJSON_CreateObject();
        cJSON_AddItemToArray(properties, property);

        char pid[256];
        snprintf(pid, sizeof(pid), "%s.%d.%d", info[i].did, info[i].siid, info[i].piid);
        cJSON_AddStringToObject(property, "pid", pid);
        if (result[i].status != 0) {
            cJSON_AddNumberToObject(property, "status", result[i].status);
        } else {
            property_value_add(property,  &result[i].val);
        }
    }

    return root;
}

cJSON *xiot_get_children_result_iq_create(const char *id, xiot_dev_summary_t dev_summary[], int dev_summary_cnt)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *iq = cJSON_AddObjectToObject(root, FIELD_IQ);
    cJSON_AddStringToObject(iq, FIELD_ID, id);
    cJSON_AddStringToObject(iq, FIELD_TYPE, TYPE_RESULT);
    cJSON_AddStringToObject(iq, FIELD_METHOD, XIOT_METHOD_GET_CHILD);
    cJSON *content = cJSON_AddObjectToObject(iq, FIELD_CONTENT);
    cJSON *children = cJSON_AddArrayToObject(content, "children");

    for (int i = 0; i < dev_summary_cnt; i ++) {
        cJSON *child = cJSON_CreateObject();
        cJSON_AddItemToArray(children, child);

        cJSON_AddStringToObject(child, FIELD_DID, dev_summary[i].did);
        cJSON *summary = cJSON_AddObjectToObject(child, "summary");
        if (dev_summary[i].dev_type != NULL) {
            cJSON_AddStringToObject(summary, FIELD_TYPE, dev_summary[i].dev_type);
        } else {
            cJSON_AddNumberToObject(summary, FIELD_PID, dev_summary[i].pid);
            cJSON_AddNumberToObject(summary, FIELD_MODEL_VERSION, dev_summary[i].feature_version);
        }
        
        cJSON_AddBoolToObject(summary, "online", dev_summary[i].online);
        cJSON_AddStringToObject(summary, "protocol", dev_summary[i].protocol);
        cJSON_AddStringToObject(summary, "parentId", dev_summary[i].parentId);
    }

    return root;
}

cJSON *xiot_get_access_key_query_iq_create(const char *id)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *iq = cJSON_AddObjectToObject(root, FIELD_IQ);
    cJSON_AddStringToObject(iq, FIELD_ID, id);
    cJSON_AddStringToObject(iq, FIELD_TYPE, TYPE_QUERY);
    cJSON_AddStringToObject(iq, FIELD_METHOD, XIOT_METHOD_GET_ACCESS_KEY);

    return root;
}

cJSON *xiot_set_access_key_query_iq_create(const char *id, const char *key)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *iq = cJSON_AddObjectToObject(root, FIELD_IQ);
    cJSON_AddStringToObject(iq, FIELD_ID, id);
    cJSON_AddStringToObject(iq, FIELD_TYPE, TYPE_QUERY);
    cJSON_AddStringToObject(iq, FIELD_METHOD, XIOT_METHOD_SET_ACCESS_KEY);
    cJSON *content = cJSON_AddObjectToObject(iq, FIELD_CONTENT);
    cJSON_AddStringToObject(content, "key", key);

    return root;
}

cJSON *xiot_get_timestamp_query_iq_create(const char *id, const char *timestamp)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *iq = cJSON_AddObjectToObject(root, FIELD_IQ);
    cJSON_AddStringToObject(iq, FIELD_ID, id);
    cJSON_AddStringToObject(iq, FIELD_TYPE, TYPE_QUERY);
    cJSON_AddStringToObject(iq, FIELD_METHOD, XIOT_METHOD_GET_TIMESTAMP);
    cJSON *content = cJSON_AddObjectToObject(iq, FIELD_CONTENT);
    cJSON_AddStringToObject(content, "originate", timestamp);
    return root;
}

cJSON *xiot_stop_transmission_query_iq_create(const char *id, const char *session_id)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *iq = cJSON_AddObjectToObject(root, FIELD_IQ);
    cJSON_AddStringToObject(iq, FIELD_ID, id);
    cJSON_AddStringToObject(iq, FIELD_TYPE, TYPE_QUERY);
    cJSON_AddStringToObject(iq, FIELD_METHOD, XIOT_METHOD_STOP_TRANSMISSION);
    cJSON *content = cJSON_AddObjectToObject(iq, FIELD_CONTENT);
    cJSON_AddStringToObject(content, "sessionId", session_id);

    return root;
}

cJSON *xiot_ping_iq_create(const char *id, int query)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *iq = cJSON_AddObjectToObject(root, FIELD_IQ);
    cJSON_AddStringToObject(iq, FIELD_ID, id);
    cJSON_AddStringToObject(iq, FIELD_TYPE, query ? TYPE_QUERY: TYPE_RESULT);
    cJSON_AddStringToObject(iq, FIELD_METHOD, XIOT_METHOD_PING);
    return root;
}

cJSON *xiot_byebye_iq_create(const char *id, int query)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *iq = cJSON_AddObjectToObject(root, FIELD_IQ);
    cJSON_AddStringToObject(iq, FIELD_ID, id);
    cJSON_AddStringToObject(iq, FIELD_TYPE, query ? TYPE_QUERY: TYPE_RESULT);
    cJSON_AddStringToObject(iq, FIELD_METHOD, XIOT_METHOD_BYEBYE);
    return root;
}

cJSON *xiot_rpc_result_iq_create(const char *id, cJSON *data)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *iq = cJSON_AddObjectToObject(root, FIELD_IQ);
    cJSON_AddStringToObject(iq, FIELD_ID, id);
    cJSON_AddStringToObject(iq, FIELD_TYPE, TYPE_RESULT);
    cJSON_AddStringToObject(iq, FIELD_METHOD, XIOT_METHOD_RPC);
    cJSON *content = cJSON_AddObjectToObject(iq, FIELD_CONTENT);
    cJSON_AddItemToObject(content, "data", data);
    return root;
}
