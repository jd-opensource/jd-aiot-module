#ifndef __WS_PROTOCOL_H__
#define __WS_PROTOCOL_H__

#include "cJSON.h"
#include <stdint.h>
#include <stdbool.h>

// // 协议类型枚举
typedef enum {
    VOICE_WS_PROTOCOL_ASR = 1,
    VOICE_WS_PROTOCOL_EVENT,
    VOICE_WS_PROTOCOL_AGENT,
    VOICE_WS_PROTOCOL_TTS,
    VOICE_WS_PROTOCOL_NOTIFY = 99
} voice_ws_protocol_type_t;

// 文本类型枚举
typedef enum {
    TEXT_TYPE_UNKNOWN = 0,
    TEXT_TYPE_IS_FINAL,
    TEXT_TYPE_PARTIAL
} text_type_t;

// asr content字段的结构体
typedef struct {
    char *text;           // 语音识别文本
    text_type_t textType; // 文本类型
    char *lang;           // 语言类型
} ws_content_asr_t;

typedef struct {
    char *roundld;
    char *role;
    char *content;
} ws_content_agent_t;

typedef struct {
    char *roundld;
    char *audioBase64;
    char *audioAue;
    int audioDuration;
    bool finish;
} ws_content_tts_t;

typedef struct {
    char *eventType;
} ws_content_event_t;


// 主要的JSON数据结构
typedef struct {
    int code;             // 状态码
    char *msg;            // 消息
    char *requestId;      // 请求ID
    char *contentType;    // 内容类型
    char *uid;            // 终端用户ID
    char *mid;            // 消息ID
    voice_ws_protocol_type_t type;
    union {
        ws_content_asr_t asr;
        ws_content_agent_t agent;
        ws_content_tts_t tts;
        ws_content_event_t event;
    };
    int64_t t;            // 时间戳
} ws_protocol_data_t;

// JSON解析结果枚举
typedef enum {
    WS_PARSE_OK = 0,
    WS_PARSE_ERROR_NULL_INPUT = -1,
    WS_PARSE_ERROR_INVALID_JSON = -2,
    WS_PARSE_ERROR_MISSING_FIELD = -3,
    WS_PARSE_ERROR_MEMORY_ALLOC = -4,
    WS_PARSE_ERROR_INVALID_TYPE = -5
} ws_parse_result_t;

// 函数声明
/**
 * @brief 解析WebSocket JSON协议数据
 * @param json_str JSON字符串
 * @param data 输出的解析结果
 * @return ws_parse_result_t 解析结果
 */
ws_parse_result_t ws_protocol_parse_json(const char *json_str, ws_protocol_data_t *data);

/**
 * @brief 释放解析后的数据内存
 * @param data 要释放的数据结构
 */
void ws_protocol_free_data(ws_protocol_data_t *data);

/**
 * @brief 初始化数据结构
 * @param data 要初始化的数据结构
 */
void ws_protocol_init_data(ws_protocol_data_t *data);

/**
 * @brief 将textType字符串转换为枚举
 * @param text_type_str 文本类型字符串
 * @return text_type_t 文本类型枚举
 */
text_type_t ws_protocol_str_to_text_type(const char *text_type_str);

/**
 * @brief 将textType枚举转换为字符串
 * @param text_type 文本类型枚举
 * @return const char* 文本类型字符串
 */
const char* ws_protocol_text_type_to_str(text_type_t text_type);

/**
 * @brief 测试JSON解析功能的示例函数
 * @return int 测试结果，0表示成功
 */
int ws_protocol_test_parse(void);
#endif