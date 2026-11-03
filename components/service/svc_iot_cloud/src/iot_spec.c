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
#include "svc_audio.h"
#include "svc_near_wake.h"
#include "ai_cloud.h"
#include "svc_dev_info.h"
#include "wifi_manager.h"

#include "iot_cloud.h"
#include "iot_property.h"
#include "iot_alarm.h"
#include "iot_timer.h"
#include "version.h"
#include "object_model.h"
#include "at_cmd_ids.h"

/* =========================== iot_spec 框架卡 ===========================
 * 职责：云端物模型请求与 MCU AT 帧互转；本地服务属性由 ESP32 直接读写。
 *
 *   来源（入口 5）              关键链路（本模块）                   去向（出口 3）
 * ① 云端读属性  ─► iot_spec_prop_read ─┬─► module_read_fill ──────► 云端回复
 *                                     └─► prop_read_dispatch ─► AT ─► MCU 读取
 * ② 云端写属性  ─► iot_spec_prop_write ┬─► prop_write_local ──────► 本地模块
 *                                      └─► prop_write_dispatch ─► AT ─► MCU 写入
 * ③ 云端动作    ─► iot_spec_invoke_action ─► action_pack ─► AT ───► MCU 调用
 * ④ MCU AT 帧   ─► iot_spec_on_at_frame ┬─► spec_prop_change ────► 云端属性变更
 *                                       ├─► spec_event_notify ────► 云端事件
 *                                       └─► spec_prop_notify ─────► 云端属性通知
 * ⑤ 全量轮询    ─► poll_timer_cb ─► protocol_req_notify_all ─► AT ► MCU 上报全部
 *
 * 时序：云端请求 → 分配 spec_result_t → 本地就地填 / MCU 异步 AT → 回调合并 → 云端回复
 * 出口：MCU（drv_at_uart_send / raw_send）、云端（xcp_client_send）、本地模块设置函数
 * ====================================================================== */

/* ============================ 上行 AT 帧目录 ============================
 * iot_spec_init 把 iot_spec_on_at_frame 注册给 svc_at_uart，分派顺序与 switch 一致。
 * SPEC_CMD_PROP_CHANGE_REPORT   → spec_prop_change   属性变更上报云端
 * SPEC_CMD_EVENT_TRIGGER_REPORT → spec_event_notify  事件发生上报云端
 * SPEC_CMD_PROP_NOTIFY_REPORT   → spec_prop_notify   属性通知上报云端
 * 定时器 iot_notify_all：poll_timer_cb → protocol_req_notify_all，每轮重新安排一次
 * ====================================================================== */

/* 本模块日志输出标签。 */
static const char *TAG = "iot_spec";

/* 每个属性应答字节携带的 MCU 协议结果码。 */
#define UART_PROTOCOL_SUCCESS                0
#define UART_PROTOCOL_WAIT_EXECUTE           1
#define UART_PROTOCOL_ERR_UNDEFINED          (-1)
#define UART_PROTOCOL_ERR_INTERNAL           (-2)
#define UART_PROTOCOL_ERR_INVALID_ACCESSKEY  (-3)
#define UART_PROTOCOL_ERR_DEVICE_NOT_FOUND   (-4)
#define UART_PROTOCOL_ERR_UNSUPPORTED_REQ    (-5)
#define UART_PROTOCOL_ERR_TIMEOUT            (-6)

/* 线协议数值格式标记。 */
enum
{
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

#define SPEC_PAYLOAD_MAX                     512
#define SPEC_PROP_READ_TIMEOUT               1000
#define SPEC_PROP_WRITE_TIMEOUT              1000
#define SPEC_INVOKE_ACTION_TIMEOUT           1000

#define SPEC_NOTIFY_FIRST_SEC                10
#define SPEC_NOTIFY_RETRY_SEC                (5 * 60)
#define SPEC_NOTIFY_OK_SEC                   (3 * 60 * 60)

/* 大端序打包与解包辅助宏。 */
#define READ_U16_BE(p)                       ((uint16_t)((p)[0] << 8 | (p)[1]))
#define READ_U32_BE(p)                       ((uint32_t)((p)[0] << 24 | (p)[1] << 16 | (p)[2] << 8 | (p)[3]))
#define READ_I16_BE(p)                       ((int16_t)READ_U16_BE(p))
#define READ_I32_BE(p)                       ((int32_t)READ_U32_BE(p))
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
#define PAYLOAD_SET_I16(buf,                 off, val) PAYLOAD_SET_UINT16(buf, off, (uint16_t)(val))
#define PAYLOAD_SET_I32(buf,                 off, val) PAYLOAD_SET_UINT32(buf, off, (uint32_t)(val))

#define SPEC_RESULT_PROP                     0
#define SPEC_RESULT_ACTION                   1

typedef struct
{
    char *id;                                /* 云端请求标识副本，用于构造异步回复。 */
    int index;                               /* 当前已填充结果数量。 */
    int prop_cnt;                            /* infos/prop_result 容量，用于限制回调写入。 */
    xiot_prop_info_t *infos;                 /* 属性标识结果数组。 */
    int result_type;                         /* 结果类别，区分属性与动作资源。 */
    union
    {
        xiot_prop_result_t *prop_result;     /* 属性处理结果数组。 */
        xiot_action_result_t *action_result; /* 动作处理结果。 */
    };
} spec_result_t;

/* 数组参数头：元素数量、统一元素类型和数组头占用的字节数。 */
typedef struct
{
    uint8_t count;                           /* 元素数量 */
    uint8_t element_type;                    /* 统一元素类型 */
    uint16_t offset;                         /* 数组头占用字节数 */
} values_array_head_t;

/* 全量属性轮询单次定时器句柄。 */
static esp_timer_handle_t s_poll_timer;
/* 下次轮询时是否同时上报本机模块属性。 */
static bool s_notify_module_on_poll;

/* DID 在单次启动期间固定；缓存以保证跨 MCU 往返时指针有效。 */
static char s_did[64];

/**
 * @brief 获取启动期间缓存的设备 DID。
 * @return DID 可用时返回缓存字符串；读取失败或为空时返回 NULL。
 */
static const char *iot_spec_did(void)
{
    /* 缓存并返回设备 DID。 */
    /* DID 缓存为空时从设备信息存储加载。 */
    if (s_did[0] == '\0')
    {
        /* 存储读取失败或读出的 DID 仍为空时表示设备标识不可用。 */
        if (dev_info_get(KV_DEV_DID, s_did, sizeof(s_did)) != ESP_OK || s_did[0] == '\0')
        {
            return NULL;
        }
    }
    return s_did;
}

/**
 * @brief 判断云连接、客户端和设备 DID 是否全部就绪。
 * @return 三项均可用时返回 true，否则返回 false。
 */
static bool iot_spec_link_ready(void)
{
    /* 检查云链路、客户端与设备标识是否就绪。 */
    return iot_cloud_is_connected() && iot_cloud_get_client() != NULL && iot_spec_did() != NULL;
}

/* 按值所属服务释放组合值里的嵌套资源。 */
static void spec_result_release_combination(uint32_t siid, xiot_prop_val_t *val)
{
    /* 闹钟组合含两条动态字符串，必须使用闹钟模块配套释放器。 */
    if (siid == AC_SRV_ALARM)
    {
        iot_alarm_combination_release(val);
    }
    /* 其余本地组合当前均由定时器模块构造。 */
    else
    {
        iot_timer_combination_release(val);
    }
}

/* 逐项释放属性结果里的字符串或组合值。 */
static void spec_result_release_props(spec_result_t *p)
{
    for (int i = 0; i < p->index; i++)
    {
        /* 当前值既是字符串且字符串指针有效时释放字符串。 */
        if (p->prop_result[i].val.type == XIOT_PROPERTY_TYPE_STRING && p->prop_result[i].val.s)
        {
            app_mem_free(p->prop_result[i].val.s);
            p->prop_result[i].val.s = NULL;
        }
        /* 当前值不是待释放字符串、而是组合值时按所属服务释放嵌套资源。 */
        else if (p->prop_result[i].val.type == XIOT_PROPERTY_TYPE_COMBINATION)
        {
            spec_result_release_combination(p->infos[i].siid, &p->prop_result[i].val);
        }
    }
}

/**
 * @brief 释放异步物模型结果上下文及其嵌套资源。
 * @param[in,out] p 待释放的结果上下文，可为 NULL。
 * @return 无。
 */
static void spec_result_release(spec_result_t *p)
{
    /* 前置条件：结果上下文为空。 */
    if (!p)
    {
        return;
    }
    /* 第 1 步：按结果类别释放属性结果或动作结果。 */
    if (p->result_type == SPEC_RESULT_PROP && p->prop_result)
    {
        spec_result_release_props(p);
    }
    else if (p->result_type == SPEC_RESULT_ACTION && p->action_result)
    {
        xiot_action_result_release(p->action_result);
        app_mem_free(p->action_result);
    }
    /* 收尾：释放请求标识副本和上下文本身。 */
    if (p->id)
    {
        app_mem_free(p->id);
    }
    app_mem_free(p);
}

/* UART 结果码共用到状态和描述的映射；两种结果结构布局不同，分别保留薄封装。 */
/**
 * @brief 将 MCU 协议结果码映射为云端状态和描述。
 * @param[in] code MCU 协议结果码。
 * @param[out] status 云端状态码输出地址。
 * @param[out] description 静态描述字符串输出地址。
 * @return 无。
 */
static void result_code_lookup(int code, int *status, const char **description)
{
    /* 将协议结果码映射为云端状态与描述。 */
    switch (code)
    {
    case UART_PROTOCOL_SUCCESS:
        *status = 0;
        *description = "OK";
        break;
    case UART_PROTOCOL_WAIT_EXECUTE:
        *status = 0;
        *description = "WAIT EXECUTE";
        break;
    case UART_PROTOCOL_ERR_INTERNAL:
        *status = -1;
        *description = "INTERNAL";
        break;
    case UART_PROTOCOL_ERR_INVALID_ACCESSKEY:
        *status = -1;
        *description = "INVALID ACCESSKEY";
        break;
    case UART_PROTOCOL_ERR_DEVICE_NOT_FOUND:
        *status = -1;
        *description = "DEVICE NOT FOUND";
        break;
    case UART_PROTOCOL_ERR_UNSUPPORTED_REQ:
        *status = -1;
        *description = "UNSUPPORTED REQ";
        break;
    case UART_PROTOCOL_ERR_TIMEOUT:
        *status = -1;
        *description = "TIMEOUT";
        break;
    case UART_PROTOCOL_ERR_UNDEFINED:
    default:
        *status = -1;
        *description = "UNDEFINED";
        break;
    }
}

/**
 * @brief 将 MCU 结果码写入属性结果。
 * @param[in] code MCU 协议结果码。
 * @param[out] result 待填写状态和描述的属性结果。
 * @return 无。
 */
static void result_code_parse(int code, xiot_prop_result_t *result)
{
    /* 解析属性结果码。 */
    result_code_lookup(code, &result->status, &result->description);
}

/**
 * @brief 将 MCU 结果码写入动作结果。
 * @param[in] code MCU 协议结果码。
 * @param[out] result 待填写状态和描述的动作结果。
 * @return 无。
 */
static void action_result_code_parse(int code, xiot_action_result_t *result)
{
    /* 解析动作结果码。 */
    result_code_lookup(code, &result->status, &result->description);
}

/* 按值格式从载荷取出原始位模式，并给出该格式占用的字节数。 */
static int prop_val_scalar_read(uint8_t type,
                                const uint8_t *payload,
                                uint32_t *raw,
                                uint16_t *used_len)
{
    switch (type)
    {
    case UART_XIOT_FORMAT_BOOL:
    case UART_XIOT_FORMAT_UINT8:
    case UART_XIOT_FORMAT_INT8:
        *raw = payload[0];
        *used_len = 1;
        return 0;
    case UART_XIOT_FORMAT_UINT16:
    case UART_XIOT_FORMAT_INT16:
        *raw = READ_U16_BE(payload);
        *used_len = 2;
        return 0;
    case UART_XIOT_FORMAT_UINT32:
    case UART_XIOT_FORMAT_INT32:
        *raw = READ_U32_BE(payload);
        *used_len = 4;
        return 0;
    default:
        return -1;
    }
}

/* 按值格式把原始位模式写进属性值。 */
static int prop_val_scalar_write(uint8_t type, uint32_t raw, xiot_prop_val_t *val)
{
    switch (type)
    {
    case UART_XIOT_FORMAT_BOOL:
        val->type = XIOT_PROPERTY_TYPE_BOOL;
        val->u = (uint8_t)raw;
        return 0;
    case UART_XIOT_FORMAT_UINT8:
        val->type = XIOT_PROPERTY_TYPE_UINT8;
        val->u = raw;
        return 0;
    case UART_XIOT_FORMAT_UINT16:
        val->type = XIOT_PROPERTY_TYPE_UINT16;
        val->u = (uint16_t)raw;
        return 0;
    case UART_XIOT_FORMAT_UINT32:
        val->type = XIOT_PROPERTY_TYPE_UINT32;
        val->u = raw;
        return 0;
    case UART_XIOT_FORMAT_INT8:
        val->type = XIOT_PROPERTY_TYPE_INT8;
        val->i = (int8_t)raw;
        return 0;
    case UART_XIOT_FORMAT_INT16:
        val->type = XIOT_PROPERTY_TYPE_INT16;
        val->i = (int16_t)raw;
        return 0;
    case UART_XIOT_FORMAT_INT32:
        val->type = XIOT_PROPERTY_TYPE_INT32;
        val->i = (int32_t)raw;
        return 0;
    default:
        return -1;
    }
}

/**
 * @brief 将 MCU 线协议中的单个属性值解析为 xiot 属性值。
 * @param[in] type MCU 属性值格式。
 * @param[in] payload 指向属性值正文的载荷。
 * @param[out] val 解析后的 xiot 属性值。
 * @param[out] used_len 本次解析消耗的载荷字节数。
 * @return 解析成功返回 0；类型或内存错误返回 -1。
 */
static int prop_val_set_scalar(uint8_t type, const uint8_t *payload, xiot_prop_val_t *val, uint16_t *used_len)
{
    /* 变量：按格式从载荷取出的原始位模式。 */
    uint32_t raw = 0;
    /* 前置条件：格式不在标量范围内，原始值取不出来。 */
    if (prop_val_scalar_read(type, payload, &raw, used_len) != 0)
    {
        return -1;
    }
    return prop_val_scalar_write(type, raw, val);
}

/* 解析协议字符串：一字节长度 + 正文，正文拷进独立缓冲区。 */
static int prop_val_set_string(const uint8_t *payload, xiot_prop_val_t *val, uint16_t *used_len)
{
    /* 协议字符串字节数。 */
    uint8_t len = payload[0];
    val->s = app_mem_alloc_psram(len + 1);
    /* 字符串存储分配失败时返回解析失败。 */
    if (!val->s)
    {
        return -1;
    }
    val->type = XIOT_PROPERTY_TYPE_STRING;
    memcpy(val->s, payload + 1, len);
    val->s[len] = '\0';
    *used_len = 1 + len;
    return 0;
}

/* 解析大端序 4 字节浮点值。 */
static int prop_val_set_float(const uint8_t *payload, xiot_prop_val_t *val, uint16_t *used_len)
{
    /* 按大端序读取的浮点位模式。 */
    uint32_t tmp = READ_U32_BE(payload);
    /* 位模式还原后的单精度浮点值。 */
    float f32;
    memcpy(&f32, &tmp, sizeof(float));
    val->type = XIOT_PROPERTY_TYPE_FLOAT;
    val->f = (double)f32;
    *used_len = 4;
    return 0;
}

/* 解析 1 字节小数位 + 8 字节定点的 NUMBER 值。 */
static int prop_val_set_number(const uint8_t *payload, xiot_prop_val_t *val, uint16_t *used_len)
{
    /* 十进制定点数的小数位数。 */
    uint8_t bit = payload[0];
    /* 拼接高低 32 位后的有符号定点整数。 */
    int64_t n = ((int64_t)(READ_U32_BE(payload + 1)) << 32) | (READ_U32_BE(payload + 5));
    val->type = XIOT_PROPERTY_TYPE_FLOAT;
    val->f = n / 1.0 / pow(10, bit);
    *used_len = 9;
    return 0;
}

/* 按格式把单个属性值正文解析成 xiot 属性值。 */
static int property_value_set(uint8_t type, const uint8_t *payload, xiot_prop_val_t *val, uint16_t *used_len)
{
    /* 载荷、输出值或消耗长度指针任一为空时无法解析。 */
    if (!payload || !val || !used_len)
    {
        return -1;
    }
    *used_len = 0;

    /* 按格式选解析器。 */
    switch (type)
    {
    case UART_XIOT_FORMAT_BOOL:
    case UART_XIOT_FORMAT_UINT8:
    case UART_XIOT_FORMAT_UINT16:
    case UART_XIOT_FORMAT_UINT32:
    case UART_XIOT_FORMAT_INT8:
    case UART_XIOT_FORMAT_INT16:
    case UART_XIOT_FORMAT_INT32:
        return prop_val_set_scalar(type, payload, val, used_len);
    case UART_XIOT_FORMAT_STRING:
        return prop_val_set_string(payload, val, used_len);
    case UART_XIOT_FORMAT_FLOAT:
        return prop_val_set_float(payload, val, used_len);
    case UART_XIOT_FORMAT_NUMBER:
        return prop_val_set_number(payload, val, used_len);
    case UART_XIOT_FORMAT_COMBINATION:
    case UART_XIOT_FORMAT_ARRAY:
        /* 暂不解析组合与数组值。 */
        return 0;
    default:
        return -1;
    }
}

/* 按格式返回固定正文的最小字节数；变长或不支持的格式返回 0。 */
static uint16_t property_value_required(uint8_t type)
{
    switch (type)
    {
    case UART_XIOT_FORMAT_BOOL:
    case UART_XIOT_FORMAT_UINT8:
    case UART_XIOT_FORMAT_INT8:
        return 1;
    case UART_XIOT_FORMAT_UINT16:
    case UART_XIOT_FORMAT_INT16:
        return 2;
    case UART_XIOT_FORMAT_UINT32:
    case UART_XIOT_FORMAT_INT32:
    case UART_XIOT_FORMAT_FLOAT:
        return 4;
    case UART_XIOT_FORMAT_NUMBER:
        return 9;
    default:
        return 0;
    }
}

/**
 * @brief 在剩余长度校验通过后解析一个基础属性值。
 * @param[in] type MCU 属性值格式。
 * @param[in] payload 指向属性值正文的载荷。
 * @param[in] remain 属性值正文剩余字节数。
 * @param[out] val 解析后的单个属性值。
 * @param[out] used_len 本次解析消耗的载荷字节数。
 * @return 解析成功返回 0；类型、长度或内存无效返回 -1。
 */
static int property_value_set_bounded(uint8_t type,
                                      const uint8_t *payload,
                                      uint16_t remain,
                                      xiot_prop_val_t *val,
                                      uint16_t *used_len)
{
    /* 前置条件：输入输出参数无效。 */
    if (!payload || !val || !used_len)
    {
        return -1;
    }
    /* 前置条件：当前基础值解析器不接收嵌套数组或组合类型。 */
    if (type == UART_XIOT_FORMAT_ARRAY || type == UART_XIOT_FORMAT_COMBINATION)
    {
        return -1;
    }
    /* 字符串至少需要一字节长度，并且剩余载荷必须覆盖完整正文。 */
    if (type == UART_XIOT_FORMAT_STRING)
    {
        if (remain < 1 || remain < (uint16_t)(1U + payload[0]))
        {
            return -1;
        }
        return property_value_set(type, payload, val, used_len);
    }

    /* 变量：该格式固定正文的最小字节数。 */
    uint16_t required = property_value_required(type);
    /* 前置条件：未知格式，或剩余载荷不足固定长度。 */
    if (required == 0 || remain < required)
    {
        return -1;
    }
    return property_value_set(type, payload, val, used_len);
}

/**
 * @brief 释放基础属性值持有的动态字符串。
 * @param[in,out] val 待释放的属性值，可为 NULL。
 * @return 无。
 */
static void property_value_release(xiot_prop_val_t *val)
{
    /* 字符串值持有独立动态缓冲区时释放该缓冲区。 */
    if (val && val->type == XIOT_PROPERTY_TYPE_STRING)
    {
        app_mem_free(val->s);
        val->s = NULL;
    }
}

/* 释放前 count 个属性值里持有的动态字符串。 */
static void prop_release_vals(xiot_prop_val_t *vals, uint8_t count)
{
    for (uint8_t i = 0; i < count; i++)
    {
        property_value_release(&vals[i]);
    }
}

/* 读数组头；不是数组时按单值处理，返回 0 成功、-1 类型或长度非法。 */
static int
values_array_head_read(uint8_t type, const uint8_t *payload, uint16_t remain, values_array_head_t *head)
{
    head->count = 1;
    head->element_type = type;
    head->offset = 0;
    /* 前置条件：不是数组，按单值解析。 */
    if (type != UART_XIOT_FORMAT_ARRAY)
    {
        return 0;
    }
    /* 前置条件：数组头不完整，读不出数量和元素类型。 */
    if (remain < 2)
    {
        return -1;
    }
    head->count = payload[0];
    head->element_type = payload[1];
    head->offset = 2;
    /* 前置条件：空数组、嵌套数组、组合数组，或正文装不下声明的元素数。 */
    if (head->count < 1 || head->element_type == UART_XIOT_FORMAT_ARRAY ||
        head->element_type == UART_XIOT_FORMAT_COMBINATION || head->count > (uint16_t)(remain - head->offset))
    {
        return -1;
    }
    return 0;
}

/* 逐项解析参数值；失败时释放已解析的部分并返回 -1。 */
static int property_values_fill(xiot_prop_val_t *values,
                                const values_array_head_t *head,
                                const uint8_t *payload,
                                uint16_t remain,
                                uint16_t *used_len)
{
    /* 变量：已解析元素占用的载荷字节数。 */
    uint16_t offset = head->offset;
    for (uint8_t i = 0; i < head->count; i++)
    {
        /* 变量：当前元素实际消耗的字节数。 */
        uint16_t item_len = 0;
        /* 前置条件：当前元素越界、类型非法或内存不足。 */
        if (property_value_set_bounded(head->element_type,
                                       payload + offset,
                                       (uint16_t)(remain - offset),
                                       &values[i],
                                       &item_len) != 0)
        {
            prop_release_vals(values, i);
            return -1;
        }
        offset += item_len;
    }
    *used_len = offset;
    return 0;
}

/**
 * @brief 解析事件或动作参数中的单值及同类型数组。
 * @param[in] type MCU 参数值格式。
 * @param[in] payload 指向参数值正文的载荷。
 * @param[in] remain 参数值正文剩余字节数。
 * @param[out] out_vals 返回动态值数组。
 * @param[out] out_val_cnt 返回值数组元素数量。
 * @param[out] used_len 本次解析消耗的载荷字节数。
 * @return 解析成功返回 0；类型、长度或内存无效返回 -1。
 */
static int property_values_set(uint8_t type,
                               const uint8_t *payload,
                               uint16_t remain,
                               xiot_prop_val_t **out_vals,
                               int *out_val_cnt,
                               uint16_t *used_len)
{
    /* 前置条件：输入输出参数无效。 */
    if (!payload || !out_vals || !out_val_cnt || !used_len)
    {
        return -1;
    }
    *out_vals = NULL;
    *out_val_cnt = 0;
    *used_len = 0;

    /* 第 1 步：读数组头，确定元素数量和统一类型。 */
    values_array_head_t head;
    if (values_array_head_read(type, payload, remain, &head) != 0)
    {
        return -1;
    }

    /* 第 2 步：按数量申请结果数组，再逐项解析；失败时释放已解析的部分。 */
    xiot_prop_val_t *values = app_mem_calloc_psram(head.count, sizeof(xiot_prop_val_t));
    /* 前置条件：结果数组分配失败。 */
    if (!values)
    {
        return -1;
    }
    if (property_values_fill(values, &head, payload, remain, used_len) != 0)
    {
        app_mem_free(values);
        return -1;
    }

    *out_vals = values;
    *out_val_cnt = head.count;
    return 0;
}

/* 编码单字节标量：格式字节 + 1 字节值。 */
static uint16_t value_put_u8(uint8_t fmt, uint8_t raw, uint8_t *payload, uint16_t cap)
{
    /* 前置条件：剩余载荷不足两个字节。 */
    if (cap < 2)
    {
        return 0;
    }
    payload[0] = fmt;
    payload[1] = raw;
    return 2;
}

/* 编码双字节标量：格式字节 + 2 字节大端值。 */
static uint16_t value_put_u16(uint8_t fmt, uint16_t raw, uint8_t *payload, uint16_t cap)
{
    /* 前置条件：剩余载荷不足三个字节。 */
    if (cap < 3)
    {
        return 0;
    }
    /* 变量：编码写入偏移。 */
    uint16_t offset = 0;
    payload[offset++] = fmt;
    PAYLOAD_SET_UINT16(payload, offset, raw);
    return offset;
}

/* 编码四字节标量：格式字节 + 4 字节大端值。 */
static uint16_t value_put_u32(uint8_t fmt, uint32_t raw, uint8_t *payload, uint16_t cap)
{
    /* 前置条件：剩余载荷不足五个字节。 */
    if (cap < 5)
    {
        return 0;
    }
    /* 变量：编码写入偏移。 */
    uint16_t offset = 0;
    payload[offset++] = fmt;
    PAYLOAD_SET_UINT32(payload, offset, raw);
    return offset;
}

/* 编码数值：格式字节、精度 6 和放大 1e6 的八字节定点数。 */
static uint16_t value_put_number(double value, uint8_t *payload, uint16_t cap)
{
    /* 前置条件：剩余载荷不足格式、精度和八字节定点值。 */
    if (cap < 10)
    {
        return 0;
    }
    /* 变量：编码写入偏移。 */
    uint16_t offset = 0;
    payload[offset++] = UART_XIOT_FORMAT_NUMBER;
    payload[offset++] = 6;
    /* 浮点值放大一百万倍后的定点整数位模式。 */
    uint64_t scaled = (uint64_t)(int64_t)(value * 1000000);
    PAYLOAD_SET_I32(payload, offset, (int32_t)(scaled >> 32));
    PAYLOAD_SET_I32(payload, offset, (int32_t)scaled);
    return offset;
}

/* 编码字符串：格式字节、一字节长度和正文。 */
static uint16_t value_put_string(const char *text, uint8_t *payload, uint16_t cap)
{
    /* 变量：待编码字符串长度；空指针按空字符串处理。 */
    size_t str_len = text ? strlen(text) : 0;
    /* 前置条件：长度超出单字节长度字段上限。 */
    if (str_len > UINT8_MAX)
    {
        return 0;
    }
    /* 前置条件：格式头、长度字段和正文总长超过容量。 */
    if ((uint32_t)2 + str_len > cap)
    {
        return 0;
    }
    /* 变量：编码写入偏移。 */
    uint16_t offset = 0;
    payload[offset++] = UART_XIOT_FORMAT_STRING;
    payload[offset++] = (uint8_t)str_len;
    /* 字符串非空时复制正文并推进偏移。 */
    if (str_len > 0)
    {
        memcpy(&payload[offset], text, str_len);
        offset += str_len;
    }
    return offset;
}

/**
 * @brief 将 xiot 属性值编码为 MCU 线协议载荷。
 * @param[in] val 待编码的 xiot 属性值。
 * @param[out] payload 编码结果输出缓冲区。
 * @param[in] cap 输出缓冲区剩余容量。
 * @return 编码成功返回写入字节数；类型不支持或容量不足返回 0。
 */
static uint16_t value_to_protocol(const xiot_prop_val_t *val, uint8_t *payload, uint16_t cap)
{
    /* 按属性类型写入协议载荷。 */
    switch (val->type)
    {
    case XIOT_PROPERTY_TYPE_BOOL:
        return value_put_u8(UART_XIOT_FORMAT_BOOL, val->u ? 1 : 0, payload, cap);
    case XIOT_PROPERTY_TYPE_UINT8:
        return value_put_u8(UART_XIOT_FORMAT_UINT8, (uint8_t)val->u, payload, cap);
    case XIOT_PROPERTY_TYPE_INT8:
        return value_put_u8(UART_XIOT_FORMAT_INT8, (uint8_t)(int8_t)val->i, payload, cap);
    case XIOT_PROPERTY_TYPE_UINT16:
        return value_put_u16(UART_XIOT_FORMAT_UINT16, (uint16_t)val->u, payload, cap);
    case XIOT_PROPERTY_TYPE_INT16:
        return value_put_u16(UART_XIOT_FORMAT_INT16, (uint16_t)(int16_t)val->i, payload, cap);
    case XIOT_PROPERTY_TYPE_UINT32:
        return value_put_u32(UART_XIOT_FORMAT_UINT32, (uint32_t)val->u, payload, cap);
    case XIOT_PROPERTY_TYPE_INT32:
        return value_put_u32(UART_XIOT_FORMAT_INT32, (uint32_t)(int32_t)val->i, payload, cap);
    case XIOT_PROPERTY_TYPE_FLOAT:
    case XIOT_PROPERTY_TYPE_NUMBER:
        return value_put_number(val->f, payload, cap);
    case XIOT_PROPERTY_TYPE_STRING:
        return value_put_string(val->s, payload, cap);
    case XIOT_PROPERTY_TYPE_COMBINATION:
        /* 组合值至少需要一个格式字节，容量不足时放弃编码。 */
        if (cap < 1)
        {
            return 0;
        }
        payload[0] = UART_XIOT_FORMAT_COMBINATION;
        return 1;
    default:
        return 0;
    }
}

/**
 * @brief 将基础 xiot 属性类型映射为数组元素的 MCU 格式。
 * @param[in] val 待映射的属性值。
 * @return 支持时返回 MCU 格式；组合值及未知类型返回 -1。
 */
static int array_element_format(const xiot_prop_val_t *val)
{
    /* 属性值为空时无法映射格式。 */
    if (!val)
    {
        return -1;
    }
    /* 按基础属性类型返回对应线协议格式。 */
    switch (val->type)
    {
    case XIOT_PROPERTY_TYPE_BOOL:
        return UART_XIOT_FORMAT_BOOL;
    case XIOT_PROPERTY_TYPE_UINT8:
        return UART_XIOT_FORMAT_UINT8;
    case XIOT_PROPERTY_TYPE_UINT16:
        return UART_XIOT_FORMAT_UINT16;
    case XIOT_PROPERTY_TYPE_UINT32:
        return UART_XIOT_FORMAT_UINT32;
    case XIOT_PROPERTY_TYPE_INT8:
        return UART_XIOT_FORMAT_INT8;
    case XIOT_PROPERTY_TYPE_INT16:
        return UART_XIOT_FORMAT_INT16;
    case XIOT_PROPERTY_TYPE_INT32:
        return UART_XIOT_FORMAT_INT32;
    case XIOT_PROPERTY_TYPE_FLOAT:
    case XIOT_PROPERTY_TYPE_NUMBER:
        return UART_XIOT_FORMAT_NUMBER;
    case XIOT_PROPERTY_TYPE_STRING:
        return UART_XIOT_FORMAT_STRING;
    default:
        return -1;
    }
}

/**
 * @brief 编码一个不携带类型字节的数组元素正文。
 * @param[in] val 待编码的基础属性值。
 * @param[out] payload 元素正文输出缓冲区。
 * @param[in] cap 输出缓冲区剩余容量。
 * @return 编码成功返回正文字节数；类型不支持或容量不足返回 0。
 */
static uint16_t array_element_to_protocol(const xiot_prop_val_t *val, uint8_t *payload, uint16_t cap)
{
    /* 输入无效时无法编码。 */
    if (!val || !payload)
    {
        return 0;
    }

    /* 数组字符串沿用来源协议的一字节长度字段。 */
    if (val->type == XIOT_PROPERTY_TYPE_STRING)
    {
        const char *text = val->s ? val->s : ""; /* 空字符串指针按空文本编码。 */
        size_t text_len = strlen(text); /* 数组字符串元素字节数。 */
        /* 字符串过长或剩余容量不足时拒绝编码。 */
        if (text_len > UINT8_MAX || cap < (uint16_t)(1U + text_len))
        {
            return 0;
        }
        payload[0] = (uint8_t)text_len;
        /* 非空字符串才复制正文。 */
        if (text_len > 0)
        {
            memcpy(payload + 1, text, text_len);
        }
        return (uint16_t)(1U + text_len);
    }

    uint8_t encoded[10] = {0}; /* 复用单值编码器的短基础值临时载荷。 */
    uint16_t encoded_len = value_to_protocol(val, encoded, sizeof(encoded)); /* 带类型字节的单值长度。 */
    int format = array_element_format(val); /* 当前元素预期的 MCU 类型。 */
    /* 单值编码失败、类型不一致或目标容量不足时拒绝当前元素。 */
    if (encoded_len <= 1 || format < 0 || encoded[0] != format || cap < (uint16_t)(encoded_len - 1U))
    {
        return 0;
    }

    uint16_t body_len = (uint16_t)(encoded_len - 1U); /* 去掉类型字节后的元素正文长度。 */
    memcpy(payload, encoded + 1, body_len);
    return body_len;
}

/* 校验数组元素是否同类型，返回统一元素格式；不支持时返回 -1。 */
static int values_array_format(const xiot_prop_val_t *vals, int val_cnt)
{
    /* 前置条件：元素数量超过一字节上限。 */
    if (val_cnt > UINT8_MAX)
    {
        return -1;
    }
    /* 变量：数组统一元素格式。 */
    int format = array_element_format(&vals[0]);
    /* 前置条件：首元素类型不支持。 */
    if (format < 0)
    {
        return -1;
    }
    /* 任一元素格式不同都表示异构数组，当前协议不支持。 */
    for (int i = 1; i < val_cnt; i++)
    {
        /* 当前元素格式与首元素不一致时拒绝编码。 */
        if (array_element_format(&vals[i]) != format)
        {
            return -1;
        }
    }
    return format;
}

/* 逐项编码数组元素正文，返回写后的偏移；任一元素失败返回 0。 */
static uint16_t values_fill_elements(const xiot_prop_val_t *vals,
                                     int val_cnt,
                                     uint8_t *payload,
                                     uint16_t offset,
                                     uint16_t cap)
{
    /* 逐项编码数组元素正文。 */
    for (int i = 0; i < val_cnt; i++)
    {
        /* 变量：当前元素正文字节数。 */
        uint16_t item_len = array_element_to_protocol(&vals[i], payload + offset, (uint16_t)(cap - offset));
        /* 当前元素无法编码时终止整个数组编码。 */
        if (item_len == 0)
        {
            return 0;
        }
        offset += item_len;
    }
    return offset;
}

/**
 * @brief 将动作参数的单值或同类型数组编码为 MCU 线协议载荷。
 * @param[in] vals 待编码的参数值数组。
 * @param[in] val_cnt 参数值数量。
 * @param[out] payload 编码结果输出缓冲区。
 * @param[in] cap 输出缓冲区剩余容量。
 * @return 编码成功返回写入字节数；参数无效、异构数组或容量不足返回 0。
 */
static uint16_t values_to_protocol(const xiot_prop_val_t *vals,
                                   int val_cnt,
                                   uint8_t *payload,
                                   uint16_t cap)
{
    /* 输入无效或没有参数值时无法编码。 */
    if (!vals || !payload || val_cnt < 1)
    {
        return 0;
    }
    /* 单值保持当前框架原有编码路径。 */
    if (val_cnt == 1)
    {
        return value_to_protocol(&vals[0], payload, cap);
    }
    /* 前置条件：元素类型不支持或数组内类型不一致。 */
    int format = values_array_format(vals, val_cnt);
    if (format < 0)
    {
        return 0;
    }
    /* 前置条件：剩余容量不足数组头的三个字节。 */
    if (cap < 3)
    {
        return 0;
    }

    /* 先写数组头：类型、数量和统一元素类型。 */
    uint16_t offset = 0;
    payload[offset++] = UART_XIOT_FORMAT_ARRAY;
    payload[offset++] = (uint8_t)val_cnt;
    payload[offset++] = (uint8_t)format;
    return values_fill_elements(vals, val_cnt, payload, offset, cap);
}

/**
 * @brief 根据 MCU 结果码和载荷生成单个属性读取结果。
 * @param[in] code MCU 返回的协议结果码，0 表示值载荷有效。
 * @param[in] type 值载荷采用的协议数据格式。
 * @param[in] payload 待解析的值载荷，必须非空。
 * @param[in] remain 值载荷剩余字节数。
 * @param[out] result 接收属性状态、描述和值的结果对象，必须非空。
 * @param[out] used_len 接收值解析消耗的载荷字节数，必须非空。
 * @return 解析完成返回 0；参数无效或成功结果的值载荷非法返回 -1。
 */
static int read_result_generate(int8_t code,
                                uint8_t type,
                                const uint8_t *payload,
                                uint16_t remain,
                                xiot_prop_result_t *result,
                                uint16_t *used_len)
{
    /* payload 提供输入、result 接收结果、used_len 接收消耗长度，任一缺失均无法生成结果。 */
    if (!payload || !result || !used_len)
    {
        return -1;
    }
    /* 默认尚未消耗值载荷。 */
    *used_len = 0;
    /* MCU 返回成功码时，继续解析属性值载荷。 */
    if (code == 0)
    {
        /* 属性值格式无效、长度不足或解析资源不足时生成解析失败结果并终止当前帧。 */
        if (property_value_set_bounded(type, payload, remain, &result->val, used_len) != 0)
        {
            result->status = -1;
            result->description = "value parse error";
            return -1;
        }
        /* 属性值解析成功时生成成功结果。 */
        result->status = 0;
        result->description = "OK";
    }
    /* MCU 返回非零协议码时，直接映射对应的失败状态与描述。 */
    else
    {
        result_code_parse(code, result);
    }
    return 0;
}

/* --- 模块侧属性变更上报（设备 -> 云端） ------------------------------------- */

/**
 * @brief 将本机标量属性变化上报到云端。
 * @param[in] siid 待上报属性所属服务ID。
 * @param[in] piid 待上报属性实例ID。
 * @param[in] fmt 属性值采用的物模型数据类型。
 * @param[in] value 待上报的无符号属性值。
 * @return 无。
 */
static void iot_prop_change_scalar(int siid, int piid, uint8_t fmt, uint32_t value)
{
    /* 云链路、客户端或设备 DID 尚未就绪时不生成上报。 */
    if (!iot_spec_link_ready())
    {
        return;
    }
    /* 当前云客户端，用于发送属性变化消息。 */
    void *client = iot_cloud_get_client();

    /* 变量：上报的属性标识，和它对应的属性值。 */
    xiot_prop_info_t info =
    {
        0
    };
    xiot_prop_val_t val =
    {
        0
    };
    info.did = iot_spec_did();
    info.siid = siid;
    info.piid = piid;
    val.type = fmt;
    val.u = value;

    /* 云消息包 ID 缓冲区，用于关联本次属性变化消息。 */
    char ids[21] =
    {
        0
    };
    xcp_client_get_packet_id(client, ids);
    /* 待发送的属性变化消息。 */
    cJSON *report = xiot_property_change_message_create(ids, &info, &val, 1);
    /* 消息创建成功时发送，并在发送后释放。 */
    if (report)
    {
        xcp_client_send(client, report);
        cJSON_Delete(report);
    }
}

/* --- 上行：MCU 主机向云端上报 ---------------------------------------------- */

/**
 * @brief 向 MCU 主机发送物模型命令处理应答。
 * @param[in] rsp_cmd 应答帧使用的协议命令字。
 * @param[in] result 应答结果码，0 表示成功，非零表示失败。
 * @return 无。
 */
static void spec_ack(uint16_t rsp_cmd, uint8_t result)
{
    /* 单字节应答载荷，保存调用方给出的结果码。 */
    uint8_t payload = result;
    drv_at_uart_raw_send(rsp_cmd, &payload, 1);
}

/* 从 offset 读一个类型字节和值正文，成功时推进 offset 并填好值。 */
static bool
prop_value_parse_at(const uint8_t *payload, uint16_t payload_len, uint16_t *offset, xiot_prop_val_t *val)
{
    /* 变量：当前属性值解析消耗的字节数。 */
    uint16_t used_len = 0;
    if (property_value_set_bounded(payload[*offset],
                                   &payload[*offset + 1],
                                   (uint16_t)(payload_len - *offset - 1),
                                   val,
                                   &used_len) != 0)
    {
        return false;
    }
    *offset += (uint16_t)(1 + used_len);
    return true;
}

/* 解析属性变更载荷的各项标识和值；任何一项越界或非法返回 false。 */
static bool
prop_change_parse(const uint8_t *payload, uint16_t payload_len, uint8_t count, xiot_prop_info_t *infos,
                  xiot_prop_val_t *vals, const char *did)
{
    /* 变量：当前载荷读取偏移，首字节是属性数量。 */
    uint16_t offset = 1;
    for (uint8_t i = 0; i < count; i++)
    {
        /* 前置条件：当前偏移再读八字节标识和一字节类型会超出载荷。 */
        if ((uint32_t)offset + 9 > payload_len)
        {
            joyinside_log_warn(TAG, "prop change: truncated at prop %u (offset=%u len=%u)",
                               (unsigned)i, (unsigned)offset, (unsigned)payload_len);
            return false;
        }
        infos[i].did = did;
        infos[i].siid = READ_U32_BE(&payload[offset]);
        offset += 4;
        infos[i].piid = READ_U32_BE(&payload[offset]);
        offset += 4;
        /* 前置条件：值正文越界、类型非法或内存不足。 */
        if (!prop_value_parse_at(payload, payload_len, &offset, &vals[i]))
        {
            joyinside_log_warn(TAG, "prop change: invalid value at prop %u", (unsigned)i);
            return false;
        }
    }
    return true;
}

/* 生成属性变更消息并提交云端；返回云端是否接受。 */
static bool prop_change_report(void *client, xiot_prop_info_t *infos, xiot_prop_val_t *vals, uint8_t count)
{
    /* 变量：云消息包 ID。 */
    char ids[21] =
    {
        0
    };
    xcp_client_get_packet_id(client, ids);
    /* 变量：待发送的属性变更消息。 */
    cJSON *report = xiot_property_change_message_create(ids, infos, vals, count);
    bool sent = (report != NULL && xcp_client_send(client, report) == 0);
    cJSON_Delete(report);
    return sent;
}

/* 解析一帧属性变更并提交云端，返回回给 MCU 的结果码。 */
static uint8_t prop_change_run(const uint8_t *payload, uint16_t payload_len, uint8_t count)
{
    /* 第 1 步：按数量申请标识与值数组。 */
    xiot_prop_info_t *infos = app_mem_calloc_psram(count, sizeof(xiot_prop_info_t));
    xiot_prop_val_t *vals = app_mem_calloc_psram(count, sizeof(xiot_prop_val_t));
    /* 前置条件：任一数组分配失败。 */
    if (!infos || !vals)
    {
        joyinside_log_err(TAG, "OOM in prop change (%u props)", (unsigned)count);
        app_mem_free(infos);
        app_mem_free(vals);
        return 1;
    }

    /* 第 2 步：整帧合法时才生成云消息并提交。 */
    /* 变量：回传 MCU 的结果，默认失败。 */
    uint8_t result = 1;
    if (prop_change_parse(payload, payload_len, count, infos, vals, iot_spec_did()) &&
        prop_change_report(iot_cloud_get_client(), infos, vals, count))
    {
        result = 0;
    }

    /* 收尾：释放值里的字符串和数组。 */
    prop_release_vals(vals, count);
    app_mem_free(infos);
    app_mem_free(vals);
    return result;
}

/**
 * @brief 解析 MCU 属性变更载荷，上报云端并向 MCU 应答。
 * @param[in] payload 属性数量及各属性标识、类型和值组成的载荷。
 * @param[in] payload_len 属性变更载荷的总字节数，用于边界校验。
 * @return 无。
 */
static void spec_prop_change(const uint8_t *payload, uint16_t payload_len)
{
    /* 前置条件：云链路未就绪，或载荷不足属性数量字段。 */
    if (!iot_spec_link_ready() || payload_len < 1)
    {
        spec_ack(SPEC_CMD_PROP_CHANGE_REPORT_RSP, 1);
        return;
    }
    /* 前置条件：属性数量为零时无需上报。 */
    if (payload[0] == 0)
    {
        spec_ack(SPEC_CMD_PROP_CHANGE_REPORT_RSP, 0);
        return;
    }
    spec_ack(SPEC_CMD_PROP_CHANGE_REPORT_RSP, prop_change_run(payload, payload_len, payload[0]));
}

/* 解析事件参数；失败时把数量收缩为已解析数量并返回 false。 */
static bool
event_notify_parse(const uint8_t *payload, uint16_t payload_len, uint8_t *count, xiot_prop_arg_t *arg)
{
    /* 变量：当前解析位置，前面九个字节是固定头部。 */
    uint16_t offset = 9;
    for (int i = 0; i < *count; i++)
    {
        /* 前置条件：当前偏移加最小参数头五字节超过总长度。 */
        if ((uint32_t)offset + 5 > payload_len)
        {
            joyinside_log_warn(TAG,
                               "event notify: truncated at arg %d (offset=%u len=%u)",
                               i,
                               (unsigned)offset,
                               (unsigned)payload_len);
            *count = (uint8_t)i;
            return false;
        }
        arg[i].info.piid = READ_U32_BE(&payload[offset]);
        offset += 4;
        /* 变量：当前事件参数的物模型数据类型。 */
        uint8_t type = payload[offset++];
        /* 变量：当前参数值实际消耗的载荷字节数。 */
        uint16_t used_len = 0;
        /* 前置条件：单值或数组参数越界、类型非法或内存不足。 */
        if (property_values_set(type,
                                &payload[offset],
                                (uint16_t)(payload_len - offset),
                                &arg[i].vals,
                                &arg[i].val_cnt,
                                &used_len) != 0)
        {
            joyinside_log_warn(TAG, "event notify: invalid value at arg %d", i);
            *count = (uint8_t)i;
            return false;
        }
        offset += used_len;
    }
    return true;
}

/* 生成事件发生消息并提交云端；返回云端是否接受。 */
static bool event_notify_report(void *client, const uint8_t *payload, xiot_prop_arg_t *arg, uint8_t count)
{
    /* 变量：事件所属服务 ID 和事件 ID，位于载荷前八字节。 */
    uint32_t siid = READ_U32_BE(&payload[0]);
    uint32_t eiid = READ_U32_BE(&payload[4]);
    /* 变量：云消息包 ID。 */
    char ids[21] =
    {
        0
    };
    xcp_client_get_packet_id(client, ids);
    /* 变量：待发送的事件消息。 */
    cJSON *report = xiot_event_occurred_message_create(ids, iot_spec_did(), siid, eiid, arg, count);
    bool sent = (report != NULL && xcp_client_send(client, report) == 0);
    cJSON_Delete(report);
    return sent;
}

/* 释放事件参数数组及其中的动态字符串。 */
static void event_notify_free(uint8_t count, xiot_prop_arg_t *arg)
{
    for (int i = 0; i < count; i++)
    {
        /* 逐项释放当前参数数组中的动态字符串。 */
        for (int j = 0; j < arg[i].val_cnt; j++)
        {
            property_value_release(&arg[i].vals[j]);
        }
        app_mem_free(arg[i].vals);
    }
    app_mem_free(arg);
}

/* 按参数数量申请事件参数数组；数量为零时不申请，也不算失败。 */
static bool event_args_alloc(uint8_t count, xiot_prop_arg_t **arg)
{
    *arg = NULL;
    /* 前置条件：无参数，不需要数组。 */
    if (count == 0)
    {
        return true;
    }
    *arg = app_mem_calloc_psram(count, sizeof(xiot_prop_arg_t));
    /* 前置条件：参数数组分配失败。 */
    if (!*arg)
    {
        joyinside_log_err(TAG, "OOM in event notify (%u args)", (unsigned)count);
        return false;
    }
    return true;
}

/*
 * 功能：解析 MCU 事件通知，生成云端事件消息并回传处理结果。
 * 参数 payload：事件载荷，依次包含服务 ID、事件 ID 和参数列表。
 * 参数 payload_len：事件载荷的字节长度，用于边界校验。
 * 返回值：无；通过事件触发响应帧返回成功或失败状态。
 */
static void spec_event_notify(const uint8_t *payload, uint16_t payload_len)
{
    /* 前置条件：链路未就绪。 */
    if (!iot_spec_link_ready())
    {
        spec_ack(SPEC_CMD_EVENT_TRIGGER_REPORT_RSP, 1);
        return;
    }
    /* 前置条件：载荷不足固定头部九字节，事件标识和数量不完整。 */
    if (payload_len < 9)
    {
        joyinside_log_warn(TAG, "event notify: truncated header (len=%u)", (unsigned)payload_len);
        spec_ack(SPEC_CMD_EVENT_TRIGGER_REPORT_RSP, 1);
        return;
    }

    /* 第 1 步：按参数数量申请数组，数量在解析失败时会被收缩。 */
    uint8_t count = payload[8];
    /* 变量：事件参数数组。 */
    xiot_prop_arg_t *arg = NULL;
    /* 前置条件：参数数组分配失败。 */
    if (!event_args_alloc(count, &arg))
    {
        spec_ack(SPEC_CMD_EVENT_TRIGGER_REPORT_RSP, 1);
        return;
    }

    /* 第 2 步：整帧合法时才生成云消息并提交；服务 ID 和事件 ID 在头部前八字节。 */
    /* 变量：回传 MCU 的结果，默认失败。 */
    uint8_t result = 1;
    if (event_notify_parse(payload, payload_len, &count, arg) &&
        event_notify_report(iot_cloud_get_client(), payload, arg, count))
    {
        result = 0;
    }
    /* 收尾：释放参数数组，回 MCU 结果。 */
    event_notify_free(count, arg);
    spec_ack(SPEC_CMD_EVENT_TRIGGER_REPORT_RSP, result);
}

/* 解析属性通知载荷的各项标识和值；失败时只保留已解析的部分。 */
static bool prop_notify_parse(const uint8_t *payload,
                              uint16_t payload_len,
                              uint8_t count,
                              xiot_prop_info_t *infos,
                              xiot_prop_val_t *vals,
                              const char *did,
                              uint8_t *parsed_count)
{
    /* 变量：当前读取偏移，首字节是属性数量。 */
    uint16_t offset = 1;
    for (uint8_t i = 0; i < count; i++)
    {
        /* 前置条件：当前偏移再读八字节标识和一字节类型会超出载荷。 */
        if ((uint32_t)offset + 9 > payload_len)
        {
            joyinside_log_warn(TAG, "prop notify: truncated at prop %u (offset=%u len=%u)",
                               (unsigned)i, (unsigned)offset, (unsigned)payload_len);
            return false;
        }
        infos[i].did = did;
        infos[i].siid = READ_U32_BE(&payload[offset]);
        offset += 4;
        infos[i].piid = READ_U32_BE(&payload[offset]);
        offset += 4;
        /* 前置条件：值正文越界、类型非法或内存不足。 */
        if (!prop_value_parse_at(payload, payload_len, &offset, &vals[i]))
        {
            joyinside_log_warn(TAG, "prop notify: invalid value at prop %u", (unsigned)i);
            return false;
        }
        (*parsed_count)++;
    }
    return true;
}

/* 生成属性通知消息并提交云端；返回云端是否接受。 */
static bool prop_notify_report(void *client, xiot_prop_info_t *infos, xiot_prop_val_t *vals, uint8_t count)
{
    /* 变量：云消息包 ID。 */
    char ids[21] =
    {
        0
    };
    xcp_client_get_packet_id(client, ids);
    /* 变量：待发送的属性通知消息。 */
    cJSON *report = xiot_property_notify_message_create(ids, infos, vals, count);
    bool sent = (report != NULL && xcp_client_send(client, report) == 0);
    cJSON_Delete(report);
    return sent;
}

/* 解析一帧属性通知并提交云端，返回回给 MCU 的结果码。 */
static uint8_t prop_notify_run(const uint8_t *payload, uint16_t payload_len, uint8_t count)
{
    /* 第 1 步：申请标识与值数组。 */
    xiot_prop_info_t *infos = app_mem_calloc_psram(count, sizeof(xiot_prop_info_t));
    xiot_prop_val_t *vals = app_mem_calloc_psram(count, sizeof(xiot_prop_val_t));
    /* 前置条件：任一数组分配失败，缩短重试间隔。 */
    if (!infos || !vals)
    {
        joyinside_log_err(TAG, "OOM in prop notify (%u props)", (unsigned)count);
        app_mem_free(infos);
        app_mem_free(vals);
        iot_spec_arm_notify_all(SPEC_NOTIFY_RETRY_SEC);
        return 1;
    }

    /* 第 2 步：整帧合法时才生成云消息并提交。 */
    /* 变量：已解析的属性数量，和回传 MCU 的结果（默认失败）。 */
    uint8_t parsed_count = 0;
    uint8_t result = 1;
    if (prop_notify_parse(payload, payload_len, count, infos, vals, iot_spec_did(), &parsed_count) &&
        prop_notify_report(iot_cloud_get_client(), infos, vals, count))
    {
        result = 0;
        iot_spec_arm_notify_all(SPEC_NOTIFY_OK_SEC);
        s_notify_module_on_poll = true;
    }
    /* 条件：解析、构造或发送任一阶段失败，缩短重试间隔。 */
    if (result != 0)
    {
        iot_spec_arm_notify_all(SPEC_NOTIFY_RETRY_SEC);
    }

    /* 收尾：释放已解析的属性值，回 MCU 结果。 */
    prop_release_vals(vals, parsed_count);
    app_mem_free(infos);
    app_mem_free(vals);
    return result;
}

/*
 * 功能：解析 MCU 属性通知，向云端上报并安排下一次全量通知。
 * 参数 payload：属性通知载荷，包含属性数量及各属性标识和值。
 * 参数 payload_len：属性通知载荷的字节长度，用于边界校验。
 * 返回值：无；通过属性通知响应帧返回结果，并更新通知调度。
 */
static void spec_prop_notify(const uint8_t *payload, uint16_t payload_len)
{
    /* 前置条件：链路未就绪。 */
    if (!iot_spec_link_ready())
    {
        spec_ack(SPEC_CMD_PROP_NOTIFY_REPORT_RSP, 1);
        return;
    }
    /* 前置条件：载荷连属性数量字段都不包含。 */
    if (payload_len < 1)
    {
        joyinside_log_warn(TAG, "prop notify: empty payload");
        spec_ack(SPEC_CMD_PROP_NOTIFY_REPORT_RSP, 1);
        return;
    }
    /* 属性数量为零表示 MCU 请求模块随后全量上报。 */
    if (payload[0] == 0)
    {
        spec_ack(SPEC_CMD_PROP_NOTIFY_REPORT_RSP, 0);
        iot_spec_arm_notify_all(SPEC_NOTIFY_OK_SEC);
        s_notify_module_on_poll = true;
        return;
    }
    spec_ack(SPEC_CMD_PROP_NOTIFY_REPORT_RSP, prop_notify_run(payload, payload_len, payload[0]));
}

/* --- 下行：云端读取属性 ----------------------------------------------------- */

/* 回复云端读属性结果，然后释放请求上下文。 */
static void prop_read_reply(spec_result_t *p, void *client)
{
    /* 变量：根据累计结果构造的读属性回复。 */
    cJSON *reply = xiot_property_read_result_iq_create(p->id, p->infos, p->prop_result, p->index);
    /* 云客户端和回复对象均有效时发送。 */
    if (client && reply)
    {
        xcp_client_send(client, reply);
    }
    cJSON_Delete(reply);
    spec_result_release(p);
}

/* 回复云端写属性结果，然后释放请求上下文。 */
static void prop_write_reply(spec_result_t *p, void *client)
{
    /* 变量：根据累计结果构造的写属性回复。 */
    cJSON *reply = xiot_property_write_result_iq_create(p->id, p->infos, p->prop_result, p->index);
    /* 云客户端和回复对象均有效时发送。 */
    if (client && reply)
    {
        xcp_client_send(client, reply);
    }
    cJSON_Delete(reply);
    spec_result_release(p);
}

/* 解析一条 MCU 读属性结果并填进结果槽位；值载荷非法返回 false。 */
static bool prop_read_item_parse(const uint8_t *payload,
                                 uint16_t payload_len,
                                 uint16_t *offset,
                                 xiot_prop_info_t *info,
                                 xiot_prop_result_t *result)
{
    info->did = iot_spec_did();
    info->siid = READ_U32_BE(&payload[*offset]);
    *offset += 4;
    info->piid = READ_U32_BE(&payload[*offset]);
    *offset += 4;
    /* 变量：当前属性的 MCU 结果码和数据格式。 */
    int8_t code = (int8_t)payload[(*offset)++];
    uint8_t type = payload[(*offset)++];
    /* 变量：当前属性值解析消耗的字节数。 */
    uint16_t used_len = 0;
    if (read_result_generate(code,
                             type,
                             &payload[*offset],
                             (uint16_t)(payload_len - *offset),
                             result,
                             &used_len) != 0)
    {
        return false;
    }
    *offset += used_len;
    return true;
}

/* 把 MCU 读属性响应逐项填进结果上下文。 */
static void prop_read_rsp_parse(const uint8_t *payload, uint16_t payload_len, spec_result_t *p)
{
    /* 变量：当前载荷读取偏移，首字节是结果数量。 */
    uint16_t offset = 0;
    /* 变量：MCU 返回的属性结果数量。 */
    uint8_t count = payload[offset++];
    for (uint8_t i = 0; i < count; i++)
    {
        /* 变量：当前结果写入位置。 */
        int index = p->index;
        /* 前置条件：写入位置已达请求容量，多余结果截断。 */
        if (index >= p->prop_cnt)
        {
            joyinside_log_warn(
                TAG, "prop read: MCU count %u exceeds request %d, truncate", (unsigned)count, p->prop_cnt);
            return;
        }
        /* 前置条件：每项至少 10 字节，不够时截断异常帧。 */
        if ((uint32_t)offset + 10 > payload_len)
        {
            joyinside_log_warn(TAG, "prop read: truncated at prop %u (offset=%u len=%u)",
                               (unsigned)i, (unsigned)offset, (unsigned)payload_len);
            return;
        }
        /* 变量：当前待填写的属性标识和读取结果。 */
        xiot_prop_info_t *info = p->infos + index;
        xiot_prop_result_t *result = p->prop_result + index;
        p->index++;
        /* 前置条件：成功结果的值载荷非法，保留当前失败结果并停止解析后续错位数据。 */
        if (!prop_read_item_parse(payload, payload_len, &offset, info, result))
        {
            return;
        }
    }
}

/*
 * 功能：处理 MCU 读属性响应，合并模块侧结果并回复云端请求。
 * 参数 payload：MCU 读属性响应载荷；为空表示超时或无响应。
 * 参数 payload_len：响应载荷字节长度，用于判断有效性和边界。
 * 参数 user_data：读属性请求上下文，保存结果数组、数量和云请求 ID。
 * 返回值：无；发送云端回复后释放请求上下文。
 */
static void prop_read_rsp_cb(const uint8_t *payload, uint16_t payload_len, void *user_data)
{
    /* 前置条件：请求上下文为空，无法关联和保存结果。 */
    if (user_data == NULL)
    {
        joyinside_log_err(TAG, "prop_read_rsp_cb: user_data is NULL");
        return;
    }
    /* 变量：读属性异步请求上下文。 */
    spec_result_t *p = (spec_result_t *)user_data;
    /* 变量：用于发送读属性回复的云客户端。 */
    void *client = iot_cloud_get_client();

    /* 解析 MCU 返回项；载荷为空或长度为零时按无响应处理。 */
    if (payload != NULL && payload_len > 0)
    {
        prop_read_rsp_parse(payload, payload_len, p);
    }
    else
    {
        joyinside_log_warn(TAG, "prop read: no MCU response; replying with module props only");
    }

    /* 收尾：回复云端并释放请求上下文。 */
    prop_read_reply(p, client);
}

/**
 * @brief 判断物模型服务是否由ESP32本地模块维护。
 * @param[in] siid 服务标识。
 * @return true表示本地处理，false表示转发外部MCU。
 */
static bool module_service_is_local(uint32_t siid)
{
    return siid == AC_SRV_DEV_INFO || siid == AC_SRV_SPEAKER || siid == AC_SRV_WIFI_CONNECTIVITY ||
           siid == XIOT_SRV_TIMER || siid == AC_SRV_JOYINSIDE || siid == AC_SRV_ALARM || siid == AC_SRV_MIC;
}

/**
 * @brief 判断写属性服务是否由ESP32本地模块执行。
 * @param[in] siid 服务标识。
 * @return true表示本地执行，false表示转发外部MCU。
 */
static bool module_service_is_writable_local(uint32_t siid)
{
    return siid == AC_SRV_SPEAKER || siid == XIOT_SRV_TIMER || siid == AC_SRV_JOYINSIDE ||
           siid == AC_SRV_ALARM || siid == AC_SRV_MIC;
}

/**
 * @brief 从设备信息存储读取字符串属性。
 * @param[in] key NVS键名。
 * @param[in] capacity 字符串缓冲区容量。
 * @param[out] out 接收属性读取结果。
 * @return 无；失败时在out中写入错误状态。
 */
static void module_read_string(const char *key, size_t capacity, xiot_prop_result_t *out)
{
    char *value = app_mem_calloc_psram(1, capacity); /* 接收NVS字符串并交给属性结果持有的缓冲区。 */
    /* 字符串缓冲区分配失败时返回内部错误。 */
    if (!value)
    {
        out->status = -1;
        out->description = "Out of memory";
        out->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
        return;
    }
    /* 键不存在或读取失败时释放缓冲区并返回属性不可用。 */
    if (dev_info_get(key, value, (int)capacity) != ESP_OK)
    {
        app_mem_free(value);
        out->status = -1;
        out->description = "Property unavailable";
        out->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
        return;
    }
    out->val.type = XIOT_PROPERTY_TYPE_STRING;
    out->val.s = value;
}

/* 未知属性统一按不支持上报。 */
static void module_read_unsupported(xiot_prop_result_t *out)
{
    out->status = -1;
    out->description = "Not support this piid";
    out->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
}

/* 读设备信息服务属性：固件版本、OEM 和硬件版本。 */
static void module_read_dev_info(uint32_t piid, xiot_prop_result_t *out)
{
    switch (piid)
    {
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
        module_read_unsupported(out);
        break;
    }
}

/* 读扬声器服务属性：音量、音频总使能和扬声器静音。 */
static void module_read_speaker(uint32_t piid, xiot_prop_result_t *out)
{
    switch (piid)
    {
    case AC_PIID_VOLUNE:
        out->val.type = XIOT_PROPERTY_TYPE_UINT8;
        out->val.i = svc_audio_get_volume();
        break;
    case AC_PIID_AUDIO_ENABLE:
        out->val.type = XIOT_PROPERTY_TYPE_BOOL;
        out->val.u = svc_audio_is_enabled() ? 1 : 0;
        break;
    case AC_PIID_SPEAKER_MUTE:
        out->val.type = XIOT_PROPERTY_TYPE_BOOL;
        out->val.u = svc_audio_is_speaker_muted() ? 1 : 0;
        break;
    default:
        module_read_unsupported(out);
        break;
    }
}

/* 读 MIC 服务属性：当前只有独立静音。 */
static void module_read_mic(uint32_t piid, xiot_prop_result_t *out)
{
    /* 已知 PIID 是静音属性时直接读音频服务。 */
    if (piid == AC_PIID_MIC_MUTE)
    {
        out->val.type = XIOT_PROPERTY_TYPE_BOOL;
        out->val.u = svc_audio_is_mic_muted() ? 1 : 0;
        return;
    }
    module_read_unsupported(out);
}

/* 读 JoyInside 服务属性：对话与唤醒相关配置。 */
static void module_read_joyinside(uint32_t piid, xiot_prop_result_t *out)
{
    switch (piid)
    {
    case AC_PIID_FULL_DUPLEX:
        out->val.type = XIOT_PROPERTY_TYPE_BOOL;
        out->val.u = svc_audio_is_full_duplex() ? 1 : 0;
        break;
    case AC_PIID_CONTINUOUS_DIALOGUE:
        out->val.type = XIOT_PROPERTY_TYPE_UINT16;
        out->val.u = ai_cloud_get_silence_seconds();
        break;
    case AC_PIID_VOICE_WAKEUP:
        out->val.type = XIOT_PROPERTY_TYPE_BOOL;
        out->val.u = svc_near_wake_is_voice_enabled() ? 1 : 0;
        break;
    case AC_PIID_NEARBY_WAKEUP:
        out->val.type = XIOT_PROPERTY_TYPE_BOOL;
        out->val.u = svc_near_wake_is_nearby_enabled() ? 1 : 0;
        break;
    case AC_PIID_VENDOR_ID:
        module_read_string(KV_JOYINSIDE_VENDORID, 32, out);
        break;
    case AC_PIID_BOT_ID:
        module_read_string(KV_JOYINSIDE_BOTID, 64, out);
        break;
    case AC_PIID_APP_ID:
        module_read_string(KV_JOYINSIDE_APPID, 32, out);
        break;
    default:
        module_read_unsupported(out);
        break;
    }
}

/* 读 WiFi 字符串属性；管理器未联网时返回空值。 */
static void module_read_wifi_str(const char *text, xiot_prop_result_t *out)
{
    out->val.type = XIOT_PROPERTY_TYPE_STRING;
    out->val.s = text ? app_mem_strdup_psram(text) : NULL;
}

/* 读 WiFi 连接信息属性：ipv4 地址、掩码、MAC 和信号强度。 */
static void module_read_wifi(uint32_t piid, xiot_prop_result_t *out)
{
    switch (piid)
    {
    case AC_PIID_IPV4_ADDR:
        module_read_wifi_str(wifi_manager_get_ip(), out);
        break;
    case AC_PIID_IPV4_SUBNET_MASK:
        module_read_wifi_str(wifi_manager_get_mask(), out);
        break;
    case AC_PIID_MAC_ADDR:
        module_read_wifi_str(wifi_manager_get_mac(), out);
        break;
    case AC_PIID_RSSI:
        out->val.type = XIOT_PROPERTY_TYPE_INT8;
        out->val.i = wifi_manager_get_rssi();
        break;
    default:
        module_read_unsupported(out);
        break;
    }
}

/**
 * @brief 读取模块本地维护的属性并追加到读属性结果。
 * @param[in,out] p 读属性结果上下文，接收属性标识和值。
 * @param[in] info 待读取属性的服务和属性标识。
 * @return 无。
 */
static void module_read_fill(spec_result_t *p, const xiot_prop_info_t *info)
{
    /* 变量：当前模块属性对应的输出标识槽位，和它的输出结果槽位。 */
    xiot_prop_info_t *out_info = p->infos + p->index;
    xiot_prop_result_t *out = p->prop_result + p->index;
    out_info->did = iot_spec_did();
    out_info->siid = info->siid;
    out_info->piid = info->piid;
    out->status = 0;
    out->description = "OK";

    /* 按服务读取设备、扬声器、网络或定时器状态。 */
    switch (info->siid)
    {
    case AC_SRV_DEV_INFO:
        module_read_dev_info(info->piid, out);
        break;
    case AC_SRV_SPEAKER:
        module_read_speaker(info->piid, out);
        break;
    case AC_SRV_MIC:
        module_read_mic(info->piid, out);
        break;
    case AC_SRV_JOYINSIDE:
        module_read_joyinside(info->piid, out);
        break;
    case AC_SRV_WIFI_CONNECTIVITY:
        module_read_wifi(info->piid, out);
        break;
    case XIOT_SRV_TIMER:
        iot_timer_prop_read_fill(info->piid, out);
        break;
    case AC_SRV_ALARM:
        iot_alarm_prop_read_fill(info->piid, out);
        break;
    default:
        break;
    }
    p->index++;
}

/* 申请结果上下文：上下文、属性标识和属性结果连续存放。 */
static spec_result_t *prop_result_alloc(const char *id, int prop_cnt)
{
    /* 变量：三段连续内存的总字节数。 */
    size_t size = sizeof(spec_result_t) + prop_cnt * sizeof(xiot_prop_info_t) +
                  prop_cnt * sizeof(xiot_prop_result_t);
    /* 变量：连续容纳上下文、属性标识和属性结果的内存。 */
    spec_result_t *p = app_mem_alloc_psram(size);
    /* 前置条件：分配失败。 */
    if (!p)
    {
        return NULL;
    }
    memset(p, 0, size);
    p->id = app_mem_strdup(id);
    p->index = 0;
    p->prop_cnt = prop_cnt;
    p->infos = (xiot_prop_info_t *)((uint8_t *)p + sizeof(spec_result_t));
    p->prop_result = (xiot_prop_result_t *)((uint8_t *)p + sizeof(spec_result_t) +
                                            prop_cnt * sizeof(xiot_prop_info_t));
    p->result_type = SPEC_RESULT_PROP;
    return p;
}

/* 申请发给 MCU 的载荷缓冲区并清零。 */
static uint8_t *prop_payload_alloc(void)
{
    /* 变量：发送给 MCU 的属性载荷缓冲区。 */
    uint8_t *payload = app_mem_alloc_psram(SPEC_PAYLOAD_MAX);
    /* 前置条件：分配失败。 */
    if (!payload)
    {
        return NULL;
    }
    memset(payload, 0, SPEC_PAYLOAD_MAX);
    return payload;
}

/* 给一个没能转发给 MCU 的属性补 Busy 结果。 */
static void prop_append_busy(spec_result_t *p, const xiot_prop_info_t *info)
{
    /* 变量：当前 MCU 属性对应的输出标识和结果槽位。 */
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

/* 给读请求里没能转发给 MCU 的属性补 Busy 结果。 */
static void prop_read_append_busy(spec_result_t *p, xiot_query_read_prop_params_t *params)
{
    for (int i = 0; i < p->prop_cnt; i++)
    {
        /* 变量：当前待判断归属的属性标识。 */
        xiot_prop_info_t *info = params->info + i;
        /* 本地属性已由模块处理，无需追加 Busy 结果。 */
        if (module_service_is_local(info->siid))
        {
            continue;
        }
        prop_append_busy(p, info);
    }
}

/* 把打包好的属性标识发给 MCU 读取；入队失败返回 false。 */
static bool prop_read_send(spec_result_t *p, const uint8_t *payload, uint16_t len)
{
    return drv_at_uart_send(SPEC_CMD_PROP_READ,
                            SPEC_CMD_PROP_READ_RSP,
                            payload,
                            len,
                            SPEC_PROP_READ_TIMEOUT,
                            prop_read_rsp_cb,
                            (void *)p);
}

/* 本地属性就地填结果，MCU 属性打包成标识；返回需要转发的属性数量。 */
static uint16_t prop_read_pack(xiot_query_read_prop_params_t *params,
                               spec_result_t *p,
                               uint8_t *payload,
                               uint16_t *out_len)
{
    /* 变量：当前载荷写入偏移，首字节留给 MCU 属性数量。 */
    uint16_t offset = 1;
    /* 变量：需要转发给 MCU 读取的属性数量。 */
    uint16_t mcu_cnt = 0;
    for (int i = 0; i < p->prop_cnt; i++)
    {
        /* 变量：当前云端请求属性的标识。 */
        xiot_prop_info_t *info = params->info + i;
        /* 本地服务由 ESP32 直接读取。 */
        if (module_service_is_local(info->siid))
        {
            module_read_fill(p, info);
            continue;
        }
        /* 其余服务由 MCU 维护，打包标识后转发读取。 */
        PAYLOAD_SET_UINT32(payload, offset, info->siid);
        PAYLOAD_SET_UINT32(payload, offset, info->piid);
        mcu_cnt++;
    }
    payload[0] = (uint8_t)mcu_cnt;
    *out_len = offset;
    return mcu_cnt;
}

/* 有 MCU 属性时发异步读取，发不出去就补 Busy 结果并立即回复云端。 */
static void prop_read_dispatch(spec_result_t *p,
                               xiot_query_read_prop_params_t *params,
                               uint8_t *payload,
                               uint16_t len,
                               uint16_t mcu_cnt)
{
    /* 变量：用于发送读属性回复的云客户端。 */
    void *client = iot_cloud_get_client();
    /* 没有 MCU 属性时直接回复模块本地读取结果。 */
    if (mcu_cnt == 0)
    {
        prop_read_reply(p, client);
        return;
    }
    /* AT 请求提交失败表示通道繁忙，需为 MCU 属性补 Busy 结果。 */
    if (!prop_read_send(p, payload, len))
    {
        prop_read_append_busy(p, params);
        prop_read_reply(p, client);
    }
    /* 发送成功后由响应回调持有上下文并回复。 */
}

/**
 * @brief 处理云端批量读属性请求，并合并模块与 MCU 的读取结果。
 * @param[in] id 云端请求标识，用于构造对应回复。
 * @param[in] read_prop_params 待读取的属性标识列表及数量。
 * @return 无；模块属性可同步回复，MCU 属性由异步回调回复。
 */
void iot_spec_prop_read(const char *id, xiot_query_read_prop_params_t *read_prop_params)
{
    /* 前置条件：请求标识为空或读属性参数为空。 */
    if (!id || !read_prop_params)
    {
        return;
    }
    /* 变量：本次请求的属性数量，也是结果数组容量。 */
    int prop_cnt = read_prop_params->prop_cnt;

    /* 第 1 步：申请结果上下文和 MCU 载荷。 */
    spec_result_t *p = prop_result_alloc(id, prop_cnt);
    /* 前置条件：结果上下文分配失败。 */
    if (!p)
    {
        joyinside_log_err(TAG, "OOM allocating read-prop result");
        return;
    }
    /* 变量：发给 MCU 的属性标识载荷。 */
    uint8_t *payload = prop_payload_alloc();
    /* 前置条件：载荷缓冲区分配失败。 */
    if (!payload)
    {
        joyinside_log_err(TAG, "OOM allocating read-prop payload");
        spec_result_release(p);
        return;
    }

    /* 第 2 步：本地属性就地填结果，MCU 属性打包后异步读取。 */
    /* 变量：打包进载荷的字节数，和需要转发的属性数量。 */
    uint16_t len = 0;
    uint16_t mcu_cnt = prop_read_pack(read_prop_params, p, payload, &len);

    /* 收尾：发送或立即回复，然后释放载荷缓冲区。 */
    prop_read_dispatch(p, read_prop_params, payload, len, mcu_cnt);
    app_mem_free(payload);
}

/* --- 下行：云端写入属性 ----------------------------------------------------- */

/* 把 MCU 写属性响应逐项填进结果上下文。 */
static void prop_write_rsp_parse(const uint8_t *payload, uint16_t payload_len, spec_result_t *p)
{
    /* 变量：当前响应载荷读取偏移，首字节是结果数量。 */
    uint16_t offset = 0;
    /* 变量：MCU 返回的写属性结果数量。 */
    uint8_t count = payload[offset++];
    for (uint8_t i = 0; i < count; i++)
    {
        /* 变量：当前结果写入位置。 */
        int index = p->index;
        /* 前置条件：写入位置已达请求容量，多余结果截断。 */
        if (index >= p->prop_cnt)
        {
            joyinside_log_warn(
                TAG, "prop write: MCU count %u exceeds request %d, truncate", (unsigned)count, p->prop_cnt);
            return;
        }
        /* 前置条件：当前偏移再读八字节标识和一字节结果码会超出载荷。 */
        if ((uint32_t)offset + 9 > payload_len)
        {
            joyinside_log_warn(TAG, "prop write: truncated at prop %u (offset=%u len=%u)",
                               (unsigned)i, (unsigned)offset, (unsigned)payload_len);
            return;
        }
        /* 变量：当前待填写的写属性标识和处理结果。 */
        xiot_prop_info_t *info = p->infos + index;
        xiot_prop_result_t *result = p->prop_result + index;
        info->did = iot_spec_did();
        info->siid = READ_U32_BE(&payload[offset]);
        offset += 4;
        info->piid = READ_U32_BE(&payload[offset]);
        offset += 4;
        /* 变量：当前属性的 MCU 写入结果码。 */
        int8_t code = (int8_t)payload[offset++];
        result_code_parse(code, result);
        p->index++;
    }
}

/**
 * @brief 处理 MCU 写属性响应，合并模块结果后回复云端。
 * @param[in] payload MCU 写属性响应载荷；为空表示超时或无响应。
 * @param[in] payload_len 响应载荷字节长度，用于边界校验。
 * @param[in] user_data 写属性异步请求上下文。
 * @return 无；发送回复后释放请求上下文。
 */
static void prop_write_rsp_cb(const uint8_t *payload, uint16_t payload_len, void *user_data)
{
    /* 前置条件：请求上下文为空，无法关联写属性结果。 */
    if (user_data == NULL)
    {
        joyinside_log_err(TAG, "prop_write_rsp_cb: user_data is NULL");
        return;
    }
    /* 变量：写属性异步请求上下文。 */
    spec_result_t *p = (spec_result_t *)user_data;
    /* 变量：用于发送写属性回复的当前云客户端。 */
    void *client = iot_cloud_get_client();

    /* 解析 MCU 返回项；载荷为空或长度为零时仅保留模块侧结果。 */
    if (payload != NULL && payload_len > 0)
    {
        prop_write_rsp_parse(payload, payload_len, p);
    }
    else
    {
        /* 空载荷表示 MCU 超时。 */
        joyinside_log_warn(TAG, "prop write: no MCU response; replying with module results only");
    }

    /* 收尾：回复云端并释放请求上下文。 */
    prop_write_reply(p, client);
}

/**
 * @brief 根据本地属性写入结果填充云端响应。
 * @param[in] err 本地业务接口返回值。
 * @param[out] result 接收成功或失败状态。
 * @return 无。
 */
static void module_write_result(esp_err_t err, xiot_prop_result_t *result)
{
    result->status = err == ESP_OK ? 0 : -1;
    result->description = err == ESP_OK ? "OK" : "Apply failed";
}

/* 把 BOOL 属性交给设置函数执行，并准备好要上报的值。 */
static esp_err_t module_write_bool(bool enabled, esp_err_t (*setter)(bool), uint32_t *report_value)
{
    esp_err_t err = setter(enabled);
    *report_value = enabled ? 1U : 0U;
    return err;
}

/* 设置音频总使能，成功后通知外部模块保持协议状态一致。 */
static esp_err_t module_write_audio_enable(const xiot_prop_val_t *val, uint32_t *report_value)
{
    /* 变量：云端请求的音频总使能状态。 */
    bool enabled = val->u != 0;
    esp_err_t err = module_write_bool(enabled, svc_audio_set_enabled, report_value);
    /* 前置条件：设置失败，不通知外部模块。 */
    if (err != ESP_OK)
    {
        return err;
    }
    /* 变量：音频使能事件的单字节载荷。 */
    uint8_t event_value = enabled ? 1 : 0;
    /* 变量：外部模块通知的投递结果。 */
    esp_err_t event_err = app_event_post_data(APP_EVT_AUDIO_ENABLE_CHANGED,
                                              &event_value,
                                              sizeof(event_value));
    /* 投递失败不回滚已经确认的硬件状态和 Flash 设置，但必须记录。 */
    if (event_err != ESP_OK)
    {
        joyinside_log_warn(TAG, "Audio enable notify dropped: %s", esp_err_to_name(event_err));
    }
    return err;
}

/* 应用扬声器音量；成功时把音频服务限制后的最终音量作为上报值。 */
static esp_err_t module_write_volume(const xiot_prop_val_t *val, uint32_t *report_value)
{
    /* 变量：音频服务限制后的最终音量。 */
    int applied_volume = 0;
    esp_err_t err = svc_audio_set_volume((int)val->i, &applied_volume);
    *report_value = (uint32_t)applied_volume;
    return err;
}

/**
 * @brief 应用模块本地维护的扬声器属性并上报最新状态。
 * @param[in] info 待写入的扬声器属性标识。
 * @param[in] val 待写入的属性值。
 * @param[out] result 接收属性执行结果。
 * @return 无。
 */
static void module_write_speaker(const xiot_prop_info_t *info,
                                 const xiot_prop_val_t *val,
                                 xiot_prop_result_t *result)
{
    /* 变量：当前扬声器属性的执行结果；设置成功后上报的最终值与它的物模型类型。 */
    esp_err_t err = ESP_ERR_NOT_SUPPORTED;
    uint32_t report_value = 0;
    uint8_t report_type = XIOT_PROPERTY_TYPE_UNKOWN;

    /* 音量经 JSON 解析为 INT32，并由音频服务限制后写入 Flash。 */
    if (info->piid == AC_PIID_VOLUNE && val->type == XIOT_PROPERTY_TYPE_INT32)
    {
        err = module_write_volume(val, &report_value);
        report_type = XIOT_PROPERTY_TYPE_UINT8;
    }
    /* 音频总使能仅接受 BOOL，由音频服务同时派生 MIC 与扬声器状态。 */
    else if (info->piid == AC_PIID_AUDIO_ENABLE && val->type == XIOT_PROPERTY_TYPE_BOOL)
    {
        err = module_write_audio_enable(val, &report_value);
        report_type = XIOT_PROPERTY_TYPE_BOOL;
    }
    /* 扬声器静音仅接受 BOOL，实际状态由 US673 的 0x0119 确认。 */
    else if (info->piid == AC_PIID_SPEAKER_MUTE && val->type == XIOT_PROPERTY_TYPE_BOOL)
    {
        err = module_write_bool(val->u != 0, svc_audio_set_speaker_muted, &report_value);
        report_type = XIOT_PROPERTY_TYPE_BOOL;
    }
    /* 已知 PIID 但类型不对时返回参数错误，而不是误报不支持。 */
    else if (info->piid == AC_PIID_VOLUNE || info->piid == AC_PIID_AUDIO_ENABLE ||
             info->piid == AC_PIID_SPEAKER_MUTE)
    {
        err = ESP_ERR_INVALID_ARG;
    }
    module_write_result(err, result);
    /* 收尾：只有业务接口成功后才上报最终属性值。 */
    if (err == ESP_OK)
    {
        iot_prop_change_scalar(AC_SRV_SPEAKER, info->piid, report_type, report_value);
    }
}

/**
 * @brief 应用MIC静音属性并上报最终状态。
 * @param[in] info 待写入的MIC属性标识。
 * @param[in] val 待写入的属性值。
 * @param[out] result 接收属性执行结果。
 * @return 无。
 */
static void module_write_mic(const xiot_prop_info_t *info,
                             const xiot_prop_val_t *val,
                             xiot_prop_result_t *result)
{
    esp_err_t err = ESP_ERR_NOT_SUPPORTED; /* MIC属性执行结果。 */
    /* MIC静音属性类型正确时交由音频服务应用。 */
    if (info->piid == AC_PIID_MIC_MUTE && val->type == XIOT_PROPERTY_TYPE_BOOL)
    {
        err = svc_audio_set_mic_muted(val->u != 0);
    }
    /* 已知PIID使用错误类型时返回参数错误。 */
    else if (info->piid == AC_PIID_MIC_MUTE)
    {
        err = ESP_ERR_INVALID_ARG;
    }

    module_write_result(err, result);
    /* MIC状态成功生效后上报独立静音偏好。 */
    if (err == ESP_OK)
    {
        iot_prop_change_scalar(AC_SRV_MIC,
                               AC_PIID_MIC_MUTE,
                               XIOT_PROPERTY_TYPE_BOOL,
                               svc_audio_is_mic_muted() ? 1U : 0U);
    }
}

/* 把连续对话静默秒数写进 Flash；超出 UINT16 表示范围时返回参数错误。 */
static esp_err_t module_write_dialogue_seconds(const xiot_prop_val_t *val, uint32_t *report_value)
{
    /* 变量：云端请求的连续对话静默秒数。 */
    int32_t requested_seconds = val->i;
    /* 前置条件：负数或超过 UINT16 范围。 */
    if (requested_seconds < 0 || requested_seconds > UINT16_MAX)
    {
        return ESP_ERR_INVALID_ARG;
    }
    /* 变量：转换后的连续对话静默秒数。 */
    uint16_t seconds = (uint16_t)requested_seconds;
    esp_err_t err = ai_cloud_write_silence_seconds_to_flash(seconds);
    *report_value = seconds;
    return err;
}

/* JoyInside 的 BOOL 可写属性与它们的设置函数。 */
static esp_err_t (*joyinside_bool_setter(uint32_t piid))(bool)
{
    switch (piid)
    {
    case AC_PIID_FULL_DUPLEX:
        return svc_audio_set_full_duplex;
    case AC_PIID_VOICE_WAKEUP:
        return svc_near_wake_set_voice_enabled;
    case AC_PIID_NEARBY_WAKEUP:
        return svc_near_wake_set_nearby_enabled;
    default:
        return NULL;
    }
}

/**
 * @brief 应用JoyInside可写配置属性并上报最终状态。
 * @param[in] info 待写入的JoyInside属性标识。
 * @param[in] val 待写入的属性值。
 * @param[out] result 接收属性执行结果。
 * @return 无。
 */
static void module_write_joyinside(const xiot_prop_info_t *info,
                                   const xiot_prop_val_t *val,
                                   xiot_prop_result_t *result)
{
    /* 变量：JoyInside 属性的执行结果。 */
    esp_err_t err = ESP_ERR_NOT_SUPPORTED;
    /* 变量：设置成功后上报的最终值，和它的物模型类型。 */
    uint32_t report_value = 0;
    uint8_t report_type = XIOT_PROPERTY_TYPE_UNKOWN;
    /* 变量：BOOL 类属性对应的设置函数，没有对应属性时为 NULL。 */
    esp_err_t (*bool_setter)(bool) = joyinside_bool_setter(info->piid);

    /* 全双工、语音唤醒、就近唤醒三个 BOOL 属性走同一路径。 */
    if (val->type == XIOT_PROPERTY_TYPE_BOOL && bool_setter)
    {
        err = module_write_bool(val->u != 0, bool_setter, &report_value);
        report_type = XIOT_PROPERTY_TYPE_BOOL;
    }
    /* 连续对话时长经 JSON 解析为 INT32，由 AI 计时模块校验范围后写入 Flash。 */
    else if (info->piid == AC_PIID_CONTINUOUS_DIALOGUE && val->type == XIOT_PROPERTY_TYPE_INT32)
    {
        err = module_write_dialogue_seconds(val, &report_value);
        report_type = XIOT_PROPERTY_TYPE_UINT16;
    }
    /* 已知可写 PIID 但类型不对时返回参数错误。 */
    else if (info->piid == AC_PIID_FULL_DUPLEX || info->piid == AC_PIID_CONTINUOUS_DIALOGUE ||
             info->piid == AC_PIID_VOICE_WAKEUP || info->piid == AC_PIID_NEARBY_WAKEUP)
    {
        err = ESP_ERR_INVALID_ARG;
    }

    module_write_result(err, result);
    /* JoyInside 状态成功生效后上报最终标量值。 */
    if (err == ESP_OK)
    {
        iot_prop_change_scalar(AC_SRV_JOYINSIDE, info->piid, report_type, report_value);
    }
}

/* 本地可写服务属性就地执行并填结果；不属于本地服务时返回 false。 */
static bool prop_write_local(const xiot_prop_info_t *info, const xiot_prop_val_t *val, spec_result_t *p)
{
    /* 前置条件：不是本模块能直接执行的服务。 */
    if (info->siid != AC_SRV_SPEAKER && info->siid != AC_SRV_MIC && info->siid != AC_SRV_JOYINSIDE &&
        info->siid != AC_SRV_ALARM && info->siid != XIOT_SRV_TIMER)
    {
        return false;
    }
    /* 变量：当前属性的输出结果槽位。 */
    xiot_prop_result_t *out = &p->prop_result[p->index];
    p->infos[p->index].did = iot_spec_did();
    p->infos[p->index].siid = info->siid;
    p->infos[p->index].piid = info->piid;
    /* 按服务交给对应的状态所有者执行。 */
    if (info->siid == AC_SRV_SPEAKER)
    {
        module_write_speaker(info, val, out);
    }
    else if (info->siid == AC_SRV_MIC)
    {
        module_write_mic(info, val, out);
    }
    else if (info->siid == AC_SRV_JOYINSIDE)
    {
        module_write_joyinside(info, val, out);
    }
    else if (info->siid == AC_SRV_ALARM)
    {
        iot_alarm_prop_write(info->piid, val, out);
    }
    else
    {
        /* 定时器属性先按成功填状态，再由定时器模块改写。 */
        out->status = 0;
        out->description = "OK";
        iot_timer_prop_write(info->piid, val, out);
    }
    p->index++;
    return true;
}

/* 把一个 MCU 属性打包进写入载荷；容量不足时回退并返回 false。 */
static bool prop_write_pack_mcu(uint8_t *payload,
                                uint16_t *offset,
                                const xiot_prop_info_t *info,
                                const xiot_prop_val_t *val)
{
    /* 前置条件：剩余容量装不下八字节属性标识。 */
    if (*offset + 8 > SPEC_PAYLOAD_MAX)
    {
        joyinside_log_warn(TAG, "write payload full; dropping MCU prop siid=%d piid=%d",
                           (int)info->siid, (int)info->piid);
        return false;
    }
    /* 变量：打包前的偏移，值编码失败时回退到这里。 */
    uint16_t saved = *offset;
    PAYLOAD_SET_UINT32(payload, *offset, info->siid);
    PAYLOAD_SET_UINT32(payload, *offset, info->piid);
    /* 变量：属性值编码后写入载荷的字节数。 */
    uint16_t n = value_to_protocol(val, &payload[*offset], SPEC_PAYLOAD_MAX - *offset);
    /* 前置条件：属性值无法编码或剩余容量不足。 */
    if (n == 0)
    {
        *offset = saved;
        joyinside_log_warn(TAG, "write payload full; dropping MCU prop siid=%d piid=%d",
                           (int)info->siid, (int)info->piid);
        return false;
    }
    *offset += n;
    return true;
}

/* 本地属性就地执行，MCU 属性打包成写入请求；返回需要转发的属性数量。 */
static uint16_t prop_write_pack(xiot_query_write_prop_params_t *params,
                                spec_result_t *p,
                                uint8_t *payload,
                                uint16_t *out_len)
{
    /* 变量：当前载荷写入偏移，首字节留给 MCU 属性数量。 */
    uint16_t offset = 1;
    /* 变量：需要转发给 MCU 写入的属性数量。 */
    uint16_t mcu_cnt = 0;
    for (int i = 0; i < p->prop_cnt; i++)
    {
        /* 变量：当前云端请求属性的标识和目标值。 */
        xiot_prop_info_t *info = params->info + i;
        xiot_prop_val_t *val = params->vals + i;
        /* 本地服务就地执行，不转发。 */
        if (prop_write_local(info, val, p))
        {
            continue;
        }
        /* 其余服务由 MCU 维护，打包标识和值后转发写入。 */
        if (prop_write_pack_mcu(payload, &offset, info, val))
        {
            mcu_cnt++;
        }
    }
    payload[0] = (uint8_t)mcu_cnt;
    *out_len = offset;
    return mcu_cnt;
}

/* 给写请求里没能转发给 MCU 的属性补 Busy 结果。 */
static void prop_write_append_busy(spec_result_t *p, xiot_query_write_prop_params_t *params)
{
    for (int i = 0; i < p->prop_cnt; i++)
    {
        /* 变量：当前待判断归属的属性标识。 */
        xiot_prop_info_t *info = params->info + i;
        /* 本地可写属性已同步处理，无需追加 Busy 结果。 */
        if (module_service_is_writable_local(info->siid))
        {
            continue;
        }
        prop_append_busy(p, info);
    }
}

/* 把打包好的属性标识和值发给 MCU 写入；入队失败返回 false。 */
static bool prop_write_send(spec_result_t *p, const uint8_t *payload, uint16_t len)
{
    return drv_at_uart_send(SPEC_CMD_METHOD_WRITE,
                            SPEC_CMD_METHOD_WRITE_RSP,
                            payload,
                            len,
                            SPEC_PROP_WRITE_TIMEOUT,
                            prop_write_rsp_cb,
                            (void *)p);
}

/* 有 MCU 属性时发异步写入，发不出去就补 Busy 结果并立即回复云端。 */
static void prop_write_dispatch(spec_result_t *p,
                                xiot_query_write_prop_params_t *params,
                                uint8_t *payload,
                                uint16_t len,
                                uint16_t mcu_cnt)
{
    /* 变量：用于发送写属性回复的云客户端。 */
    void *client = iot_cloud_get_client();
    /* 没有 MCU 属性时直接回复模块本地写入结果。 */
    if (mcu_cnt == 0)
    {
        prop_write_reply(p, client);
        return;
    }
    /* AT 请求提交失败表示通道繁忙，需为 MCU 属性补 Busy 结果。 */
    if (!prop_write_send(p, payload, len))
    {
        prop_write_append_busy(p, params);
        prop_write_reply(p, client);
    }
    /* 发送成功后由响应回调持有上下文并回复。 */
}

/**
 * @brief 处理云端批量写属性请求，并合并模块与 MCU 的写入结果。
 * @param[in] id 云端请求标识，用于构造对应回复。
 * @param[in] write_prop_params 待写入的属性标识、属性值及数量。
 * @return 无；模块属性可同步回复，MCU 属性由异步回调回复。
 */
void iot_spec_prop_write(const char *id, xiot_query_write_prop_params_t *write_prop_params)
{
    /* 前置条件：请求标识为空或写属性参数为空。 */
    if (!id || !write_prop_params)
    {
        return;
    }
    /* 变量：本次请求的属性数量，也是结果数组容量。 */
    int prop_cnt = write_prop_params->prop_cnt;

    /* 第 1 步：申请结果上下文和 MCU 载荷。 */
    spec_result_t *p = prop_result_alloc(id, prop_cnt);
    /* 前置条件：结果上下文分配失败。 */
    if (!p)
    {
        joyinside_log_err(TAG, "OOM allocating write-prop result");
        return;
    }
    /* 变量：发给 MCU 的属性标识和值载荷。 */
    uint8_t *payload = prop_payload_alloc();
    /* 前置条件：载荷缓冲区分配失败。 */
    if (!payload)
    {
        joyinside_log_err(TAG, "OOM allocating write-prop payload");
        spec_result_release(p);
        return;
    }

    /* 第 2 步：本地属性就地执行，MCU 属性打包后异步写入。 */
    /* 变量：打包进载荷的字节数，和需要转发的属性数量。 */
    uint16_t len = 0;
    uint16_t mcu_cnt = prop_write_pack(write_prop_params, p, payload, &len);

    /* 收尾：发送或立即回复，然后释放载荷缓冲区。 */
    prop_write_dispatch(p, write_prop_params, payload, len, mcu_cnt);
    app_mem_free(payload);
}

/* --- 下行：云端调用非 OTA 动作 --------------------------------------------- */

/* 解析一条动作返回参数；越界、类型非法或内存不足返回 false。 */
static bool
action_arg_parse(const uint8_t *payload, uint16_t payload_len, uint16_t *offset, xiot_prop_arg_t *arg)
{
    /* 前置条件：当前偏移再读四字节标识和一字节类型会超过载荷。 */
    if ((uint32_t)*offset + 5 > payload_len)
    {
        return false;
    }
    arg->info.piid = READ_U32_BE(&payload[*offset]);
    *offset += 4;
    /* 变量：当前返回参数的数据格式。 */
    uint8_t type = payload[(*offset)++];
    /* 变量：当前返回参数值解析消耗的字节数。 */
    uint16_t used_len = 0;
    if (property_values_set(type,
                            &payload[*offset],
                            (uint16_t)(payload_len - *offset),
                            &arg->vals,
                            &arg->val_cnt,
                            &used_len) != 0)
    {
        return false;
    }
    *offset += used_len;
    return true;
}

/* 解析动作返回参数；任一参数非法时释放已解析前缀并置失败结果。 */
static void action_args_parse(const uint8_t *payload,
                              uint16_t payload_len,
                              uint16_t offset,
                              xiot_action_result_t *results)
{
    /* 变量：已完整解析并需要释放的参数数量。 */
    uint8_t parsed_arg_cnt = 0;
    /* 变量：全部参数是否都通过边界与类型校验。 */
    bool args_parse_ok = true;
    for (uint8_t i = 0; i < results->action.arg_cnt; i++)
    {
        /* 前置条件：当前偏移再读四字节标识和一字节类型会超过载荷。 */
        if ((uint32_t)offset + 5 > payload_len)
        {
            joyinside_log_warn(TAG, "invoke action: truncated at arg %u (offset=%u len=%u)",
                               (unsigned)i, (unsigned)offset, (unsigned)payload_len);
            args_parse_ok = false;
            break;
        }
        /* 前置条件：返回参数越界、类型非法或内存不足。 */
        if (!action_arg_parse(payload, payload_len, &offset, &results->action.args[i]))
        {
            joyinside_log_warn(TAG, "invoke action: invalid value at arg %u", (unsigned)i);
            args_parse_ok = false;
            break;
        }
        parsed_arg_cnt++;
    }
    /* 条件：任一返回参数非法，释放已解析前缀并向云端返回无参数失败结果。 */
    if (!args_parse_ok)
    {
        results->action.arg_cnt = parsed_arg_cnt;
        xiot_action_result_release(results);
        results->action.arg_cnt = 0;
        results->action.args = NULL;
        results->status = -1;
        results->description = "value parse error";
    }
}

/* 按 MCU 声明的参数数量申请返回参数数组；申请失败时置 INTERNAL。 */
static bool action_args_alloc(xiot_action_result_t *results)
{
    results->action.args = app_mem_calloc_psram(results->action.arg_cnt, sizeof(xiot_prop_arg_t));
    /* 前置条件：返回参数数组分配失败。 */
    if (results->action.args == NULL)
    {
        joyinside_log_err(TAG, "OOM in invoke-action response");
        results->status = -1;
        results->description = "INTERNAL";
        results->action.arg_cnt = 0;
        return false;
    }
    return true;
}

/* 解析 MCU 动作响应；返回 false 表示已经填好失败结果，直接回复即可。 */
static bool action_result_parse(const uint8_t *payload, uint16_t payload_len, xiot_action_result_t *results)
{
    /* 前置条件：载荷不足动作标识、结果码和参数数量的十字节固定头。 */
    if (payload_len < 10)
    {
        joyinside_log_warn(TAG, "invoke action: truncated header (len=%u)", (unsigned)payload_len);
        results->status = -1;
        results->description = "value parse error";
        results->action.arg_cnt = 0;
        results->action.args = NULL;
        return false;
    }
    /* 变量：当前响应载荷读取偏移。 */
    uint16_t offset = 0;
    results->action.info.siid = READ_U32_BE(&payload[offset]);
    offset += 4;
    results->action.info.aiid = READ_U32_BE(&payload[offset]);
    offset += 4;
    /* 变量：MCU 返回的动作执行结果码。 */
    int8_t code = (int8_t)payload[offset++];
    action_result_code_parse(code, results);
    /* 变量：MCU 声明的动作返回参数数量。 */
    uint8_t declared_arg_cnt = payload[offset++];
    results->action.arg_cnt = declared_arg_cnt;
    /* 返回参数数量为零时不需要参数数组。 */
    if (declared_arg_cnt == 0)
    {
        results->action.args = NULL;
        return true;
    }
    /* 前置条件：返回参数数组申请失败。 */
    if (!action_args_alloc(results))
    {
        return false;
    }
    action_args_parse(payload, payload_len, offset, results);
    return true;
}

/* 生成 MCU 超时结果。 */
static void action_result_timeout(xiot_action_result_t *results)
{
    joyinside_log_warn(TAG, "invoke action: no MCU response; replying TIMEOUT");
    results->status = -1;
    results->description = "TIMEOUT";
    results->action.arg_cnt = 0;
    results->action.args = NULL;
}

/**
 * @brief 解析 MCU 动作响应并向云端返回动作执行结果。
 * @param[in] payload MCU 动作响应载荷；为空表示超时或无响应。
 * @param[in] payload_len 响应载荷字节长度，用于边界校验。
 * @param[in] user_data 动作异步请求上下文。
 * @return 无；发送回复后释放动作结果和请求上下文。
 */
static void invoke_action_rsp_cb(const uint8_t *payload, uint16_t payload_len, void *user_data)
{
    /* 前置条件：请求上下文为空，无法关联动作结果。 */
    if (user_data == NULL)
    {
        joyinside_log_err(TAG, "invoke_action_rsp_cb: user_data is NULL");
        return;
    }
    /* 变量：动作异步请求上下文。 */
    spec_result_t *p = (spec_result_t *)user_data;
    /* 变量：用于发送动作回复的当前云客户端。 */
    void *client = iot_cloud_get_client();
    /* 变量：累计动作状态、标识和返回参数的云端结果。 */
    xiot_action_result_t results =
    {
        0
    };
    results.action.info.did = iot_spec_did();

    /* 第 1 步：解析 MCU 动作结果；空载荷按超时处理。 */
    if (payload != NULL && payload_len > 0)
    {
        (void)action_result_parse(payload, payload_len, &results);
    }
    else
    {
        action_result_timeout(&results);
    }

    /* 收尾：构造并发送动作回复，释放动作结果和请求上下文。 */
    cJSON *reply = xiot_action_result_iq_create(p->id, &results, 1);
    /* 云客户端和回复对象均有效时发送。 */
    if (client && reply)
    {
        xcp_client_send(client, reply);
    }
    xiot_action_result_release(&results);
    cJSON_Delete(reply);
    spec_result_release(p);
}

/* 申请动作请求上下文并记住云端请求标识。 */
static spec_result_t *action_result_ctx_alloc(const char *id)
{
    /* 变量：动作异步请求上下文。 */
    spec_result_t *p = app_mem_alloc_psram(sizeof(spec_result_t));
    /* 前置条件：分配失败。 */
    if (!p)
    {
        return NULL;
    }
    memset(p, 0, sizeof(spec_result_t));
    p->id = app_mem_strdup(id);
    p->index = 0;
    p->infos = NULL;
    p->action_result = NULL;
    p->result_type = SPEC_RESULT_ACTION;
    return p;
}

/* 把首个动作的标识和参数打包成 MCU 载荷，返回写入字节数。 */
static uint16_t action_pack(const xiot_action_t *action, uint8_t *payload)
{
    /* 变量：当前载荷写入偏移。 */
    uint16_t offset = 0;
    PAYLOAD_SET_UINT32(payload, offset, action->info.siid);
    PAYLOAD_SET_UINT32(payload, offset, action->info.aiid);
    /* 变量：载荷中参数数量字段的位置，打包完再回填。 */
    uint16_t arg_cnt_pos = offset;
    payload[offset++] = 0;
    for (int i = 0; i < action->arg_cnt; i++)
    {
        /* 前置条件：剩余容量不足四字节参数标识。 */
        if (offset + 4 > SPEC_PAYLOAD_MAX)
        {
            joyinside_log_warn(TAG, "action payload full; truncating args at %d/%d", i, action->arg_cnt);
            break;
        }
        /* 变量：打包前的偏移，值编码失败时回退到这里。 */
        uint16_t saved = offset;
        PAYLOAD_SET_UINT32(payload, offset, action->args[i].info.piid);
        /* 变量：当前参数值编码后写入载荷的字节数。 */
        uint16_t n = values_to_protocol(action->args[i].vals,
                                        action->args[i].val_cnt,
                                        &payload[offset],
                                        SPEC_PAYLOAD_MAX - offset);
        /* 前置条件：参数值无法编码或剩余容量不足。 */
        if (n == 0)
        {
            offset = saved;
            joyinside_log_warn(TAG, "action payload full; truncating args at %d/%d", i, action->arg_cnt);
            break;
        }
        offset += n;
        /* 参数值整段写进载荷后才计入数量，截断时数量停在已写入的个数。 */
        payload[arg_cnt_pos]++;
    }
    return offset;
}

/* 把动作标识和参数发给 MCU 调用；入队失败返回 false。 */
static bool action_send(spec_result_t *p, const uint8_t *payload, uint16_t len)
{
    return drv_at_uart_send(SPEC_CMD_METHOD_INVOKE_ACTION,
                            SPEC_CMD_METHOD_INVOKE_ACTION_RSP,
                            payload,
                            len,
                            SPEC_INVOKE_ACTION_TIMEOUT,
                            invoke_action_rsp_cb,
                            (void *)p);
}

/* AT 通道繁忙时向云端回复 BUSY，并释放动作上下文。 */
static void action_reply_busy(const char *id, const xiot_action_t *action, spec_result_t *p)
{
    /* 变量：用于发送 Busy 动作回复的当前云客户端。 */
    void *client = iot_cloud_get_client();
    /* 变量：AT 通道繁忙时返回的动作失败结果。 */
    xiot_action_result_t results =
    {
        0
    };
    results.status = -7;
    results.description = "BUSY";
    results.action.arg_cnt = 0;
    results.action.args = NULL;
    results.action.info = action->info;

    /* 变量：AT 通道繁忙时构造的动作回复。 */
    cJSON *reply = xiot_action_result_iq_create(id, &results, 1);
    /* 云客户端和回复对象均有效时发送。 */
    if (client && reply)
    {
        xcp_client_send(client, reply);
    }
    xiot_action_result_release(&results);
    cJSON_Delete(reply);
    spec_result_release(p);
}

/**
 * @brief 处理云端动作调用，将首个动作及其参数转发给 MCU。
 * @param[in] id 云端请求标识，用于构造对应回复。
 * @param[in] action_in 云端动作列表；当前仅处理首个动作。
 * @return 无；发送失败时同步回复 Busy，成功时由异步回调回复。
 */
void iot_spec_invoke_action(const char *id, xiot_query_action_params_t *action_in)
{
    /* 前置条件：请求标识为空、动作参数为空，或动作数量不足一个。 */
    if (!id || !action_in || action_in->action_cnt < 1)
    {
        return;
    }

    /* 第 1 步：申请动作上下文和 MCU 载荷。 */
    spec_result_t *p = action_result_ctx_alloc(id);
    /* 前置条件：上下文分配失败。 */
    if (!p)
    {
        joyinside_log_err(TAG, "OOM allocating action result");
        return;
    }
    /* 变量：发给 MCU 的动作标识和参数载荷。 */
    uint8_t *payload = prop_payload_alloc();
    /* 前置条件：载荷缓冲区分配失败。 */
    if (!payload)
    {
        joyinside_log_err(TAG, "OOM allocating action payload");
        spec_result_release(p);
        return;
    }

    /* 第 2 步：打包首个动作并提交异步调用。 */
    /* 变量：本次转发的首个云端动作，和打包出的载荷字节数。 */
    const xiot_action_t *action = &action_in->actions[0];
    uint16_t len = action_pack(action, payload);
    /* AT 动作请求提交失败表示通道繁忙，需立即回复 Busy。 */
    if (!action_send(p, payload, len))
    {
        action_reply_busy(id, action, p);
    }
    /* 发送成功后由响应回调持有上下文并回复。 */
    app_mem_free(payload);
}

/* --- 全量通知轮询（设备请求 MCU 主机上报全部属性） -------------------------- */

/**
 * @brief 请求 MCU 上报全部物模型属性。
 * @return 无。
 */
static void protocol_req_notify_all(void)
{
    drv_at_uart_raw_send(SPEC_CMD_REQ_PROP_NOTIFY_ALL, NULL, 0);
}

/**
 * @brief 处理全量属性轮询定时器到期事件。
 * @param[in] arg 定时器回调上下文，当前未使用。
 * @return 无。
 */
static void poll_timer_cb(void *arg)
{
    (void)arg;
    /* 云链路未连接时不轮询；重连流程负责重新启动定时器。 */
    if (!iot_cloud_is_connected())
    {
        return; /* 链路断开，重连回调会重新启动 */
    }
    /* 本轮被标记需要补报模块属性时，先上报一次并清除标记。 */
    if (s_notify_module_on_poll)
    {
        s_notify_module_on_poll = false;
        iot_property_module_notify(iot_cloud_get_client());
    }
    protocol_req_notify_all();
    /* 60 秒后重试，主机通知成功后延长至 3 小时。 */
    iot_spec_arm_notify_all(60);
}

/**
 * @brief 按指定延时重新安排一次全量属性通知轮询。
 * @param[in] timeout_sec 距离下次轮询的秒数。
 * @return 无。
 */
void iot_spec_arm_notify_all(int32_t timeout_sec)
{
    /* 轮询定时器尚未创建时无法安排通知。 */
    if (!s_poll_timer)
    {
        return;
    }
    s_notify_module_on_poll = false;
    esp_timer_stop(s_poll_timer); /* 未运行时忽略无效状态错误 */
    esp_timer_start_once(s_poll_timer, (uint64_t)timeout_sec * 1000000ULL);
}

/* --- 上行 AT 帧路由（注册到 svc_at_uart） ----------------------------------- */

/**
 * @brief 校验并按命令字路由 MCU 上报的物模型 AT 帧。
 * @param[in] action_id AT 帧命令字，用于选择具体物模型处理器。
 * @param[in] payload AT 帧载荷。
 * @param[in] len AT 帧载荷字节长度。
 * @param[in] ctx 注册处理器时提供的上下文，当前未使用。
 * @return 无。
 */
static void iot_spec_on_at_frame(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx)
{
    (void)ctx;
    /* 载荷为空或长度为零时无法路由有效物模型帧。 */
    if (!payload || len == 0)
    {
        joyinside_log_warn(TAG, "empty object-model frame 0x%04X", (unsigned)action_id);
        return;
    }
    switch (action_id)
    {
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

/**
 * @brief 初始化物模型全量通知定时器并注册 AT 帧处理器。
 * @return 无。
 */
void iot_spec_init(void)
{
    /* 轮询定时器尚未创建时才创建单次定时器。 */
    if (s_poll_timer == NULL)
    {
        /* args：全量通知定时器的回调与调试名称配置。 */
        const esp_timer_create_args_t args =
        {
            .callback = poll_timer_cb,
            .name = "iot_notify_all",
        };
        /* 定时器创建失败时记录错误，AT 帧处理器仍继续注册。 */
        if (esp_timer_create(&args, &s_poll_timer) != ESP_OK)
        {
            joyinside_log_err(TAG, "Failed to create notify-all timer");
        }
    }
    svc_at_uart_set_spec_handler(iot_spec_on_at_frame, NULL);
    joyinside_log_info(TAG, "iot_spec bridge ready (object-model <-> AT)");
}
