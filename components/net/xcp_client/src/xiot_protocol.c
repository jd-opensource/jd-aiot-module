#include <string.h>
#include <assert.h>
#include <time.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include <float.h>
#include <stdint.h>
#include "xiot_protocol.h"
#include "joyinside_log.h"
static const char *TAG = "xiot";

typedef struct {
    int did_cnt;
    char **dids;
} did_vector_t;

typedef struct {
    xiot_cloud_msg_t cloud_msg;
    did_vector_t did_vector;
} _msg_internal_t;

#define DID_NULL        ""

/* XIoT 报文分两类：iq 用 method 标识动作，query 带 id 必有 result 应答；
   message 用 topic+type 两级标识，单向推送不需要应答 */
#define XIOT_METHOD_RPC                     "urn:xiot:rpc"                /* 透传 RPC 调用，按 did+data */
#define XIOT_METHOD_PING                    "urn:xiot:ping"               /* 心跳保活，双向，建议 10 秒一次 */
#define XIOT_METHOD_BYEBYE                  "urn:xiot:bye-bye"            /* 云端下线通知，文档未列出 */
#define XIOT_METHOD_GET_PROP                "urn:xiot:get-properties"     /* 读属性，按 pid 列表返回 value */
#define XIOT_METHOD_SET_PROP                "urn:xiot:set-properties"     /* 写属性，按 pid+value 列表下发 */
#define XIOT_METHOD_ACTION                  "urn:xiot:invoke-actions"     /* 执行动作，入参 in，成功回 out */
#define XIOT_METHOD_GET_CHILD               "urn:xiot:get-children"       /* 读取所有子设备 did+summary */
#define XIOT_METHOD_GET_ACCESS_KEY          "urn:xiot:get-access-key"     /* 查询 AccessKey 供扫码绑定 */
#define XIOT_METHOD_SET_ACCESS_KEY          "urn:xiot:set-access-key"     /* 修改 AccessKey，等价于设备复位 */

#define XIOT_METHOD_START_TRANSMISSION      "urn:xiot:start-transmission" /* 开始数据转发，指定 keepalive */
#define XIOT_METHOD_TRANSMIT                "urn:xiot:transmit"           /* 转发数据，IQ 方式有应答 */
#define XIOT_METHOD_STOP_TRANSMISSION       "urn:xiot:stop-transmission"  /* 结束转发，keepalive 内可复用 */

#define XIOT_METHOD_GET_TIMESTAMP           "urn:xiot:get-timestamp"      /* 获取网络时间，NTP 四时间戳同步 */

#define TOPIC_DEVICE                        "urn:xiot:device"       /* 设备域：子设备、属性、事件 */
#define TOPIC_OWNERSHIP                     "urn:xiot:ownership"    /* 归属域：绑定、解绑 */
#define TOPIC_TRANSMISSION                  "urn:xiot:transmission" /* 转发域：会话建立、异常 */

#define TYPE_QUERY                          "query"                 /* iq 类型：云端下发的请求 */
#define TYPE_RESULT                         "result"                /* iq 类型：设备请求的回包 */
#define TYPE_ERROR                          "error"                 /* iq 类型：云端返回错误 */
#define TYPE_CHILD_ADD                      "children-added"        /* message 类型：子设备已添加 */
#define TYPE_CHILD_REMOVE                   "children-removed"      /* message 类型：子设备已删除 */
#define TYPE_PROPERTIES_CHANGED             "properties-changed"    /* 属性真实变化，触发场景 */
#define TYPE_PROPERTY_CHANGED               "property-changed"      /* 单属性版，同 properties-changed */
#define TYPE_PROPERTIES_NOTIFY              "properties-notify"     /* 属性通知，刷新 UI 用 */
#define TYPE_PROPERTY_NOTIFY                "property-notify"       /* 单属性版，同 properties-notify */
#define TYPE_EVNT_OCCUR                     "event-occurred"        /* 事件已发生，含 eid/oid/arguments */
#define TYPE_SUMMARY_CHANGE                 "summary-changed"       /* 摘要变化，主要是上下线 */
#define TYPE_BIND                           "ownership-taken"       /* 设备被绑定，加 owner */
#define TYPE_UNBIND                         "ownership-disclaimed"  /* 设备被解绑，最后一个 owner 解绑 */
#define TYPE_SESSION_CREATED                "session-created"       /* 转发会话建立成功 */
#define TYPE_EXCEPTION                      "exception"             /* 转发异常 */
#define TYPE_STATUS_CHANGED                 "status-changed"        /* 云端初始化完成，ready=true */

#define FIELD_IQ                            "iq"            /* 顶层：请求/应答包 */
#define FIELD_MESSAGE                       "message"       /* 顶层：事件推送包 */
#define FIELD_ID                            "id"            /* 报文编号，回包原样带回 */
#define FIELD_TYPE                          "type"          /* 报文类型，见 TYPE_* 定义 */
#define FIELD_METHOD                        "method"        /* iq 接口名，见 XIOT_METHOD_* */
#define FIELD_TIMESTAMP                     "timestamp"     /* 时间戳，校时用 */
#define FIELD_CONTENT                       "content"       /* iq 的业务数据 */
#define FIELD_PAYLOAD                       "payload"       /* message 的业务数据 */
#define FIELD_TOPIC                         "topic"         /* message 的主题 */
#define FIELD_DID                           "did"           /* 设备 ID */
#define FIELD_PID                           "productId"     /* productId：产品 ID，不是属性 pid */
#define FIELD_MODEL_VERSION                 "productVersion" /* productVersion：产品版本号 */


#define FIELD_VALUE                         "value"         /* 属性值 / 入参值 */

#define CJSON_PARSE_AND_CHECK(buf, len, check_type, fail_call) \
cJSON *root; \
do { \
    root = cJSON_ParseWithLengthOpts(buf, len, NULL, 0); \
    if (root == NULL || !check_type(root)) { \
        joyinside_log_warn(TAG, "[%s:%d] cJSON parse fail\n", __func__, __LINE__); \
        fail_call; \
    } \
} while (0)

#define CJSON_GET_FIELD_AND_CHECK_TYPE(par, field, check_type, fail_call) \
cJSON *field; \
do { \
    field = cJSON_GetObjectItem(par, #field); \
    if (field == NULL || !check_type(field)) { \
        joyinside_log_warn(TAG, "[%s:%d] field %s not find or type not match", __func__, __LINE__, #field); \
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
        joyinside_log_warn(TAG, "malloc did(%d) fail", did_len + 1);
        return DID_NULL;
    }

    memcpy(new_did, did, did_len);
    new_did[did_len] = 0;

    char **tmp_dids = (char **)realloc(did_vector->dids, (did_vector->did_cnt + 1) * sizeof(char *));
    if (tmp_dids == NULL) {
        free(new_did);
        joyinside_log_err(TAG, "realloc did_vector to (%d) fail", did_vector->did_cnt + 1);
        return DID_NULL;
    }

    tmp_dids[did_vector->did_cnt] = new_did;
    did_vector->dids = tmp_dids;
    did_vector->did_cnt ++;

    return new_did;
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
    if (strlen(piid_str_start) == 0)
        goto parse_fail;

    info->siid = atoi(siid_str_start);
    info->piid = atoi(piid_str_start);
    info->did = did_get(did_vector, did_str_start, did_str_end - did_str_start);

    return 0;

parse_fail:
    joyinside_log_err(TAG, "propstr format error, want(did.siid.piid), real(%s)", propstr);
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
    if (strlen(aiid_str_start) == 0)
        goto parse_fail;

    info->siid = atoi(siid_str_start);
    info->aiid = atoi(aiid_str_start);
    info->did = did_get(did_vector, did_str_start, did_str_end - did_str_start);

    return 0;

parse_fail:
    joyinside_log_err(TAG, "aidstr format error, want(did.siid.aiid), real(%s)", aidstr);
    return -1;
}

static int get_property_value(cJSON *value, xiot_prop_val_t *val, int has_combination)
{
    if (cJSON_IsBool(value)) {
        val->type = XIOT_PROPERTY_TYPE_BOOL;
        val->u = cJSON_IsTrue(value);
    } else if (cJSON_IsString(value)) {
        val->type = XIOT_PROPERTY_TYPE_STRING;
        val->s = strdup(cJSON_GetStringValue(value));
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
        val->type = XIOT_PROPERTY_TYPE_COMBINATION;
        xiot_props_t *props = (xiot_props_t *)calloc(1, sizeof(xiot_props_t));
		if(!props)
		{
			joyinside_log_err(TAG, "malloc props fail\r\n");
			return -1;
		}		
        val->p = props;
        int cnt = cJSON_GetArraySize(value);
        if (cnt > 0) {
            props->infos = (xiot_prop_info_t *)calloc(cnt, sizeof(xiot_prop_info_t));
			if(!props->infos)
			{
				joyinside_log_err(TAG, "malloc props->infos fail\r\n");
				return -1;
			}		
            props->vals = (xiot_prop_val_t *)calloc(cnt, sizeof(xiot_prop_val_t));
			if(!props->vals)
			{
				joyinside_log_err(TAG, "malloc props->vals fail\r\n");
				return -1;
			}				
        }
        for (int i = 0; i < cnt; i++) {
            cJSON *p = cJSON_GetArrayItem(value, i);
            cJSON *piid = cJSON_GetObjectItem(p, "piid");
            cJSON *pVal = cJSON_GetObjectItem(p, "value");
            if (!piid || !cJSON_IsNumber(piid) || !pVal) {
                joyinside_log_err(TAG, "combination val item(%d) piid or value err", i);
                return -1;
            }
            xiot_prop_info_t *info = props->infos + i;
            xiot_prop_val_t *v = props->vals + i;
            info->piid = cJSON_GetNumberValue(piid);
            int ret = get_property_value(pVal, v, 0);
            if (ret != 0) {
                joyinside_log_err(TAG, "combination val item(%d) get value err", i);
                return ret;
            }
            props->prop_cnt ++;
        }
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
		joyinside_log_err(TAG, "malloc read_prop->info fail\r\n");
		return -1;
	}	
    for (int i = 0; i < prop_cnt; i++) {
        cJSON *property = cJSON_GetArrayItem(properties, i);
        if (!cJSON_IsString(property)) {
            joyinside_log_err(TAG, "read properties array not string type");
            return -1;
        }
        int ret = propstr2info(cJSON_GetStringValue(property), read_prop->info + i, did_vec);
        if (ret != 0) {
            joyinside_log_err(TAG, "get prop info fail");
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
		joyinside_log_err(TAG, "malloc write_prop->info fail\r\n");
		return -1;
	}		
    write_prop->vals = (xiot_prop_val_t *)calloc(prop_cnt, sizeof(xiot_prop_val_t));
	if(!write_prop->vals)
	{
		joyinside_log_err(TAG, "malloc write_prop->info fail\r\n");
		return -1;
	}		
    for (int i = 0; i < prop_cnt; i++) {
        cJSON *property = cJSON_GetArrayItem(properties, i);
        if (!cJSON_IsObject(property)) {
            joyinside_log_err(TAG, "read properties array not object type");
            return -1;
        }
        CJSON_GET_FIELD_AND_CHECK_TYPE(property, pid, cJSON_IsString, return -1);
        CJSON_GET_FIELD_AND_CHECK_TYPE(property, value, _cjson_is_normal_value, return -1);
        int ret = propstr2info(cJSON_GetStringValue(pid), write_prop->info + i, did_vec);
        if (ret != 0) {
            joyinside_log_err(TAG, "get prop info fail");
            return ret;
        }
        get_property_value(value, write_prop->vals + i, 1);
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
		joyinside_log_err(TAG, "malloc args->vals fail\r\n");
		return -1;
	}		
    for (int i = 0; i < value_cnt; i++) {
        cJSON *value = cJSON_GetArrayItem(values, i);
        if (get_property_value(value, args->vals + i, 1)) {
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
		joyinside_log_err(TAG, "malloc action->args fail\r\n");
		return -1;
	}

    for (int i = 0; i < arg_cnt; i++) {
        cJSON *param = cJSON_GetArrayItem(in, i);
        if (!cJSON_IsObject(param)) {
            joyinside_log_err(TAG, "read in array not object type");
            return -1;
        }

        CJSON_GET_FIELD_AND_CHECK_TYPE(param, piid, cJSON_IsNumber, return -1);
        CJSON_GET_FIELD_AND_CHECK_TYPE(param, values, cJSON_IsArray, return -1);
        action->args[i].info.piid = cJSON_GetNumberValue(piid);
        if (property_values_parse(values, action->args + i) != 0) {
            joyinside_log_err(TAG, "parse action values fail");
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
		joyinside_log_err(TAG, "malloc action_invoke->actions fail\r\n");
		return -1;
	}

    for (int i = 0; i < action_cnt; i++) {
        cJSON *action = cJSON_GetArrayItem(actions, i);
        if (!cJSON_IsObject(action)) {
            joyinside_log_err(TAG, "read actions array not object type");
            return -1;
        }
        CJSON_GET_FIELD_AND_CHECK_TYPE(action, aid, cJSON_IsString, return -1);
        int ret = aidstr2info(cJSON_GetStringValue(aid), &action_invoke->actions[i].info, did_vector);
        if (ret != 0) {
            joyinside_log_err(TAG, "parse action[%d] aid(%s) fail", i, cJSON_GetStringValue(aid));
            return -1;
        }
        cJSON *in = cJSON_GetObjectItem(action, "in");
        if (in) {
            if (!cJSON_IsArray(in)) {
                joyinside_log_err(TAG, "find filed in but type not array");
                return -1;
            }
            ret = action_in_params_parse(in, action_invoke->actions + i);
            if (ret != 0) {
                joyinside_log_err(TAG, "parse action[%d] params fail", i);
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
        joyinside_log_err(TAG, "find field(%s), but type not object", FIELD_CONTENT);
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
        joyinside_log_err(TAG, "iq type(%s) error", cJSON_GetStringValue(type));
        return -1;
    }

    if (msg->cloud_msg.type == XIOT_MSG_TYPE_ERROR) {
        CJSON_GET_FIELD_AND_CHECK_TYPE(iq, method, cJSON_IsString, return -1);
        joyinside_log_err(TAG, "iq type.method(%s.%s) err", cJSON_GetStringValue(type), cJSON_GetStringValue(method));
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

    /* Cloud init-complete signal (urn:xiot:connection status-changed). Its payload is
       {ready, timestamp} — none of the appId/ownerId/did that message_parse_payload
       requires — so consume it here and return before the tail. Only ready==true is a
       report trigger; anything else is consumed silently (type stays ERROR -> upper
       layer's dispatch default, harmless). */
    if (!strcmp(cJSON_GetStringValue(type), TYPE_STATUS_CHANGED)) {
        cJSON *ready = cJSON_GetObjectItem(payload, "ready");
        if (cJSON_IsTrue(ready)) {
            msg->cloud_msg.type = XIOT_MSG_TYPE_MESSAGE_CLOUD_READY;
            msg->cloud_msg.id = strdup(cJSON_GetStringValue(id));
        }
        return 0;
    }

    if (!strcmp(cJSON_GetStringValue(topic), TOPIC_OWNERSHIP)) {
        joyinside_log_info(TAG, "want topic(%s), real(%s)", TOPIC_OWNERSHIP, cJSON_GetStringValue(topic));
    }
    if (!strcmp(cJSON_GetStringValue(topic), TOPIC_TRANSMISSION)) {
        
        joyinside_log_info(TAG, "want topic(%s), real(%s)", TOPIC_TRANSMISSION, cJSON_GetStringValue(topic));
        if (!strcmp(cJSON_GetStringValue(type), TYPE_SESSION_CREATED)) {
            CJSON_GET_FIELD_AND_CHECK_TYPE(payload, sessionId, cJSON_IsString, return -1);
            joyinside_log_info(TAG, "session-created success, sessionId:%s", cJSON_GetStringValue(sessionId));
        } else if (!strcmp(cJSON_GetStringValue(type), TYPE_EXCEPTION)) {
            CJSON_GET_FIELD_AND_CHECK_TYPE(payload, exception, cJSON_IsString, return -1);
            CJSON_GET_FIELD_AND_CHECK_TYPE(payload, sessionId, cJSON_IsString, return -1);
            joyinside_log_err(TAG, "sessionId: %s, exception: %s", cJSON_GetStringValue(sessionId), cJSON_GetStringValue(exception));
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
        joyinside_log_err(TAG, "message type(%s) error", cJSON_GetStringValue(type));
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
        joyinside_log_err(TAG, "find field(%s), but type not object", FIELD_IQ);
        goto parse_fail;
    }
    cJSON *message = cJSON_GetObjectItem(root, FIELD_MESSAGE);
    if (message && !cJSON_IsObject(message)) {
        joyinside_log_err(TAG, "find field(%s), but type not object", FIELD_MESSAGE);
        goto parse_fail;
    }

    if ((!iq && !message) || (iq && message)) {
        joyinside_log_err(TAG, "find field(%s) and field(%s) together", FIELD_IQ, FIELD_MESSAGE);
        goto parse_fail;
    }

    int ret = -1;
    _msg_internal_t *_msg = (_msg_internal_t *)calloc(1, sizeof(_msg_internal_t));
	if(!_msg)
	{
		joyinside_log_err(TAG, "malloc _msg fail\r\n");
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
    if (!root) {
        joyinside_log_err(TAG, "Create root error.");
        goto xiot_property_change_message_create_err;
    }
    cJSON *message = cJSON_AddObjectToObject(root, FIELD_MESSAGE);
    if (!message) {
        joyinside_log_err(TAG, "add message to root error.");
        goto xiot_property_change_message_create_err;
    }
    cJSON_AddStringToObject(message, FIELD_ID, id);
    cJSON_AddStringToObject(message, FIELD_TOPIC, TOPIC_DEVICE);
    cJSON_AddStringToObject(message, FIELD_TYPE, TYPE_PROPERTIES_CHANGED);
    cJSON *payload = cJSON_AddObjectToObject(message, FIELD_PAYLOAD);
    if (!payload) {
        joyinside_log_err(TAG, "add payload to root error.");
        goto xiot_property_change_message_create_err;
    }
    cJSON *properties = cJSON_AddArrayToObject(payload, "properties");
    if (!properties) {
        joyinside_log_err(TAG, "add the properties to root error.");
        goto xiot_property_change_message_create_err;
    }
    cJSON_AddNumberToObject(payload, FIELD_TIMESTAMP, time(NULL));

    for (int i = 0; i < prop_cnt; i++) {
        cJSON *property = cJSON_CreateObject();
        if (!property) {
            joyinside_log_err(TAG, "add property to root error.");
            goto xiot_property_change_message_create_err;
        }
        cJSON_AddItemToArray(properties, property);

        char pid[96];
        snprintf(pid, sizeof(pid), "%s.%d.%d", infos[i].did, infos[i].siid, infos[i].piid);
        cJSON_AddStringToObject(property, "pid", pid);
        property_value_add(property, vals + i);
    }
	return root;

xiot_property_change_message_create_err:
    if (root) {
        cJSON_Delete(root);
        root = NULL;
    }
    return NULL;
}

cJSON *xiot_property_notify_message_create(const char *id, xiot_prop_info_t infos[], xiot_prop_val_t vals[], int prop_cnt)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
		joyinside_log_err(TAG, " cJSON_CreateObject in xiot_property_notify_message_create error.");
        return NULL;
    }
    cJSON *message = cJSON_AddObjectToObject(root, FIELD_MESSAGE);
    if (!message) {
		joyinside_log_err(TAG, "cJSON_AddObjectToObject(%s) error in %s", FIELD_MESSAGE, __func__);
		goto xiot_property_notify_message_create_err;
    }
    cJSON_AddStringToObject(message, FIELD_ID, id);
    cJSON_AddStringToObject(message, FIELD_TOPIC, TOPIC_DEVICE);
    cJSON_AddStringToObject(message, FIELD_TYPE, TYPE_PROPERTIES_NOTIFY);
    cJSON *payload = cJSON_AddObjectToObject(message, FIELD_PAYLOAD);
    cJSON *properties = cJSON_AddArrayToObject(payload, "properties");
    cJSON_AddNumberToObject(payload, FIELD_TIMESTAMP, time(NULL));

    for (int i = 0; i < prop_cnt; i++) {
        cJSON *property = cJSON_CreateObject();
        cJSON_AddItemToArray(properties, property);

        char pid[96];
        snprintf(pid, sizeof(pid), "%s.%d.%d", infos[i].did, infos[i].siid, infos[i].piid);
        cJSON_AddStringToObject(property, "pid", pid);
        property_value_add(property, vals + i);
    }

	return root;

xiot_property_notify_message_create_err:
	if (root) {
		cJSON_Delete(root);
	}
    return NULL;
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

        char pid[96];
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

        char pid[96];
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
