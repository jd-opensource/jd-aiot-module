#ifndef __XIOT_PROTOCOL_H__
#define __XIOT_PROTOCOL_H__

#include <stdint.h>
#include "cJSON.h"

enum {
    XIOT_PROPERTY_TYPE_UNKOWN = 0,
    XIOT_PROPERTY_TYPE_BOOL,
    XIOT_PROPERTY_TYPE_UINT8,
    XIOT_PROPERTY_TYPE_UINT16,
    XIOT_PROPERTY_TYPE_UINT32,
    XIOT_PROPERTY_TYPE_INT8,
    XIOT_PROPERTY_TYPE_INT16,
    XIOT_PROPERTY_TYPE_INT32,
    XIOT_PROPERTY_TYPE_INIT64,
    XIOT_PROPERTY_TYPE_FLOAT,
    XIOT_PROPERTY_TYPE_STRING,
    //XIOT_PROPERTY_TYPE_TLV8,
    //XIOT_PROPERTY_TYPE_HEX,
    XIOT_PROPERTY_TYPE_COMBINATION,
    XIOT_PROPERTY_TYPE_NUMBER,
    XIOT_PROPERTY_TYPE_MAX,
};

typedef struct {
    const char *did;
    uint16_t siid;
    uint16_t piid;
} xiot_prop_info_t;

struct xiot_props_s;
typedef struct {
    int type;
    union {
        uint32_t u;
        int32_t  i;
        int64_t  i64;
        double   f;
        char    *s;
        struct xiot_props_s *p;
    };
} xiot_prop_val_t;

typedef struct xiot_props_s {
    xiot_prop_info_t *infos;
    xiot_prop_val_t *vals;
    int prop_cnt;
} xiot_props_t;

typedef struct {
    const char *did;
    const char *dev_type;
    int pid;
    int feature_version;
    const char *parentId;
    const char *protocol;
    int online;
} xiot_dev_summary_t;

typedef struct {
    xiot_prop_info_t info;
    xiot_prop_val_t *vals;
    int val_cnt;
} xiot_prop_arg_t;

typedef struct {
    const char *did;
    uint16_t siid;
    uint16_t aiid;
} xiot_action_info_t;

typedef struct {
    xiot_action_info_t info;
    xiot_prop_arg_t *args;
    int arg_cnt;
} xiot_action_t;

typedef struct {
    xiot_action_t action;
    int status;
    const char *description;
} xiot_action_result_t;

typedef struct {
    int status;
    const char *description;
    xiot_prop_val_t val;
} xiot_prop_result_t;


cJSON *xiot_summary_change_message_create(const char *id, xiot_dev_summary_t *dev_summary);
cJSON *xiot_child_add_message_create(const char *id, const char *parent_did, xiot_dev_summary_t dev_summary[], int dev_summary_cnt);
cJSON *xiot_child_remove_message_create(const char *id, const char *parent_did, const char *dev_did[], int dev_cnt);
cJSON *xiot_event_occurred_message_create(const char *id, const char *did, uint16_t siid, uint16_t eiid, const xiot_prop_arg_t args[], int args_cnt);
cJSON *xiot_property_change_message_create(const char *id, xiot_prop_info_t info[], xiot_prop_val_t vals[], int prop_cnt);
cJSON *xiot_property_notify_message_create(const char *id, xiot_prop_info_t infos[], xiot_prop_val_t vals[], int prop_cnt);

cJSON *xiot_action_result_iq_create(const char *id, xiot_action_result_t result[], int result_cnt);
cJSON *xiot_property_write_result_iq_create(const char *id, xiot_prop_info_t info[], xiot_prop_result_t result[], int prop_cnt);
cJSON *xiot_property_read_result_iq_create(const char *id, xiot_prop_info_t info[], xiot_prop_result_t result[], int prop_cnt);
cJSON *xiot_get_children_result_iq_create(const char *id, xiot_dev_summary_t dev_summary[], int dev_summary_cnt);

cJSON *xiot_get_access_key_query_iq_create(const char *id);
cJSON *xiot_set_access_key_query_iq_create(const char *id, const char *key);

cJSON *xiot_get_timestamp_query_iq_create(const char *id, const char *timestamp);

cJSON *xiot_ping_iq_create(const char *id, int query);
cJSON *xiot_byebye_iq_create(const char *id, int query);

cJSON *xiot_rpc_result_iq_create(const char *id, cJSON *data);
//
/* 云端消息类型：iq 报文按 method 归类，message 报文按 topic+type 归类 */
enum {
    XIOT_MSG_TYPE_ERROR = 0,                    /* 未识别或解析失败，取值为 0 */
    XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP,          /* 云端写属性，set-properties 请求 */
    XIOT_MSG_TYPE_IQ_QUERY_READ_PROP,           /* 云端读属性，get-properties 请求 */
    XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS,      /* 云端执行动作，invoke-actions 请求 */
    XIOT_MSG_TYPE_IQ_QUERY_READ_CHILDS,         /* 云端要子设备列表，get-children 请求 */
    XIOT_MSG_TYPE_IQ_QUERT_PING,                /* 云端心跳，ping 请求 */
    XIOT_MSG_TYPE_IO_QUERY_BYEBYE,              /* 云端下线通知，bye-bye 请求 */
    XIOT_MSG_TYPE_IQ_RESULT_BYEBYE,             /* 下线通知的回包 */
    XIOT_MSG_TYPE_IQ_RESULT_PING,               /* 心跳回包 */
    XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY,     /* 云端下发 AccessKey */
    XIOT_MSG_TYPE_IQ_RESULT_SET_ACCESS_KEY,     /* 改 AccessKey 的回包 */
    XIOT_MSG_TYPE_MESSAGE_CHILDREN_ADDED,       /* 子设备已添加 */
    XIOT_MSG_TYPE_MESSAGE_CHILDREN_REMOVED,     /* 子设备已删除 */
    XIOT_MSG_TYPE_MESSAGE_PROPERTIES_CHANGED,   /* 属性真实变化，触发场景 */
    XIOT_MSG_TYPE_MESSAGE_EVENT_OCCURRED,       /* 事件已发生 */
    XIOT_MSG_TYPE_MESSAGE_SUMMARY_CHANGED,      /* 摘要变化，主要是上下线 */
    XIOT_MSG_TYPE_MESSAGE_DEV_BIND,             /* 设备被绑定，ownership-taken */
    XIOT_MSG_TYPE_MESSAGE_DEV_UNBIND,           /* 设备被解绑，ownership-disclaimed */
    XIOT_MSG_TYPE_IO_QUERY_RPC,                 /* 云端透传 RPC 调用 */
    XIOT_MSG_TYPE_IQ_QUERT_START_TRANSMISSION,  /* 请求开始数据转发 */
    XIOT_MSG_TYPE_IQ_QUERT_TRANSMIT,            /* IQ 方式转发数据 */
    XIOT_MSG_TYPE_IQ_QUERT_STOP_TRANSMISSION,   /* 请求结束数据转发 */
    XIOT_MSG_TYPE_IQ_RESULT_START_TRANSMISSION, /* 开始转发的回包 */
    XIOT_MSG_TYPE_IQ_RESULT_TRANSMIT,           /* 转发数据的回包 */
    XIOT_MSG_TYPE_IQ_RESULT_STOP_TRANSMISSION,  /* 结束转发的回包 */
    XIOT_MSG_TYPE_IQ_QUERT_GET_TIMESTAMP,       /* 设备取网络时间 */
    XIOT_MSG_TYPE_IQ_RESULT_GET_TIMESTAMP,      /* 时间戳回包 */
    XIOT_MSG_TYPE_IQ_ERROR,                     /* iq.type=error，云端报错 */
    XIOT_MSG_TYPE_MESSAGE_CLOUD_READY,          /* 云端初始化完成，可以上报属性 */
};

typedef struct {
    char *did;
    cJSON *data;
} xiot_query_rpc_params_t;

typedef struct {
    int prop_cnt;
    xiot_prop_info_t *info;
    xiot_prop_val_t *vals;
} xiot_query_write_prop_params_t;

typedef struct {
    int prop_cnt;
    xiot_prop_info_t *info;
} xiot_query_read_prop_params_t;

typedef struct {
    char *parent_did;
} xiot_query_child_params_t;

typedef struct {
    xiot_action_t *actions;
    int action_cnt;
} xiot_query_action_params_t;

typedef struct {
    char *access_key;
} xiot_result_get_access_key_t;

typedef struct {
    char *receive;
    char *transmit;
} xiot_result_get_timestamp_t;

typedef struct {
    char *appId;
    char *ownerId;
    char *did;
} xiot_message_bind_info_t;

typedef struct {
    char *id;
    int type;
    union {
        xiot_query_write_prop_params_t write_prop;
        xiot_query_read_prop_params_t read_prop;
        xiot_query_child_params_t query_child;
        xiot_query_action_params_t action_invoke;
        xiot_result_get_access_key_t get_key;
        xiot_message_bind_info_t dev_bind_unbind;
        xiot_query_rpc_params_t rpc;
        xiot_result_get_timestamp_t get_timestamp;
    };
} xiot_cloud_msg_t;

xiot_cloud_msg_t *xiot_cloud_msg_parse(const char *msg, int len);
void xiot_cloud_msg_free(xiot_cloud_msg_t *msg);

void xiot_action_result_release(xiot_action_result_t *result);

#endif

