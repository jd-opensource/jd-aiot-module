#include "ws_protocol.h"
#include <string.h>
#include <stdlib.h>
#include "esp_log.h"

static const char *TAG = "WS_PROTOCOL";

// 辅助函数：安全地复制字符串
static char* safe_strdup(const char* src) {
    if (src == NULL) {
        return NULL;
    }
    
    size_t len = strlen(src) + 1;
    char* dst = malloc(len);
    if (dst == NULL) {
        ESP_LOGE(TAG, "Memory allocation failed for string copy");
        return NULL;
    }
    
    memcpy(dst, src, len);
    return dst;
}

// 辅助函数：从cJSON对象中安全获取字符串
static char* get_json_string(cJSON* json, const char* key) {
    cJSON* item = cJSON_GetObjectItem(json, key);
    if (item == NULL || !cJSON_IsString(item)) {
        return NULL;
    }
    return safe_strdup(cJSON_GetStringValue(item));
}

// 辅助函数：从cJSON对象中安全获取整数
static bool get_json_int(cJSON* json, const char* key, int* value) {
    cJSON* item = cJSON_GetObjectItem(json, key);
    if (item == NULL || !cJSON_IsNumber(item)) {
        return false;
    }
    *value = cJSON_GetNumberValue(item);
    return true;
}

// 辅助函数：从cJSON对象中安全获取64位整数
static bool get_json_int64(cJSON* json, const char* key, int64_t* value) {
    cJSON* item = cJSON_GetObjectItem(json, key);
    if (item == NULL || !cJSON_IsNumber(item)) {
        return false;
    }
    *value = (int64_t)cJSON_GetNumberValue(item);
    return true;
}

// 辅助函数：从cJSON对象中安全获取布尔值
static bool get_json_bool(cJSON* json, const char* key, bool* value) {
    cJSON* item = cJSON_GetObjectItem(json, key);
    if (item == NULL || !cJSON_IsBool(item)) {
        return false;
    }
    *value = cJSON_IsTrue(item);
    return true;
}

void ws_protocol_init_data(ws_protocol_data_t *data) {
    if (data == NULL) {
        return;
    }
    
    memset(data, 0, sizeof(ws_protocol_data_t));
}

void ws_protocol_free_data(ws_protocol_data_t *data) {
    if (data == NULL) {
        return;
    }
    
    // 释放基本字符串字段
    if (data->msg) {
        free(data->msg);
        data->msg = NULL;
    }
    
    if (data->requestId) {
        free(data->requestId);
        data->requestId = NULL;
    }
    
    if (data->contentType) {
        free(data->contentType);
        data->contentType = NULL;
    }
    
    if (data->uid) {
        free(data->uid);
        data->uid = NULL;
    }
    
    if (data->mid) {
        free(data->mid);
        data->mid = NULL;
    }
    
    // 根据contentType释放union中的内容
    if (data->contentType) {
        if (strcmp(data->contentType, "ASR") == 0) {
            // 释放ASR内容
            if (data->asr.text) {
                free(data->asr.text);
                data->asr.text = NULL;
            }
            if (data->asr.lang) {
                free(data->asr.lang);
                data->asr.lang = NULL;
            }
        } else if (strcmp(data->contentType, "AGENT") == 0) {
            // 释放Agent内容
            if (data->agent.roundld) {
                free(data->agent.roundld);
                data->agent.roundld = NULL;
            }
            if (data->agent.role) {
                free(data->agent.role);
                data->agent.role = NULL;
            }
            if (data->agent.content) {
                free(data->agent.content);
                data->agent.content = NULL;
            }
        } else if (strcmp(data->contentType, "TTS") == 0) {
            // 释放TTS内容
            if (data->tts.roundld) {
                free(data->tts.roundld);
                data->tts.roundld = NULL;
            }
            if (data->tts.audioBase64) {
                free(data->tts.audioBase64);
                data->tts.audioBase64 = NULL;
            }
            if (data->tts.audioAue) {
                free(data->tts.audioAue);
                data->tts.audioAue = NULL;
            }
        } else if (strcmp(data->contentType, "EVENT") == 0) {
            if (data->event.eventType) {
                free(data->event.eventType);
                data->event.eventType = NULL;
            }
        }
    }
    
    // 重置结构体
    ws_protocol_init_data(data);
}

text_type_t ws_protocol_str_to_text_type(const char *text_type_str) {
    if (text_type_str == NULL) {
        return TEXT_TYPE_UNKNOWN;
    }
    
    if (strcmp(text_type_str, "IS_FINAL") == 0) {
        return TEXT_TYPE_IS_FINAL;
    } else if (strcmp(text_type_str, "PARTIAL") == 0) {
        return TEXT_TYPE_PARTIAL;
    }
    
    return TEXT_TYPE_UNKNOWN;
}

const char* ws_protocol_text_type_to_str(text_type_t text_type) {
    switch (text_type) {
        case TEXT_TYPE_IS_FINAL:
            return "IS_FINAL";
        case TEXT_TYPE_PARTIAL:
            return "PARTIAL";
        case TEXT_TYPE_UNKNOWN:
        default:
            return "UNKNOWN";
    }
}

// 解析ASR content对象
static ws_parse_result_t parse_asr_content(cJSON* content_json, ws_content_asr_t* asr_content) {
    if (content_json == NULL || asr_content == NULL) {
        return WS_PARSE_ERROR_NULL_INPUT;
    }
    
    // 解析text字段
    asr_content->text = get_json_string(content_json, "text");
    if (asr_content->text == NULL) {
        ESP_LOGW(TAG, "Missing or invalid 'text' field in ASR content");
    }
    
    // 解析textType字段
    char* text_type_str = get_json_string(content_json, "textType");
    if (text_type_str != NULL) {
        asr_content->textType = ws_protocol_str_to_text_type(text_type_str);
        free(text_type_str);
    } else {
        asr_content->textType = TEXT_TYPE_UNKNOWN;
        ESP_LOGW(TAG, "Missing or invalid 'textType' field in ASR content");
    }
    
    // 解析lang字段
    asr_content->lang = get_json_string(content_json, "lang");
    if (asr_content->lang == NULL) {
        ESP_LOGW(TAG, "Missing or invalid 'lang' field in ASR content");
    }
    
    return WS_PARSE_OK;
}

static ws_parse_result_t parse_event_content(cJSON* content_json, ws_content_event_t* event_content)
{
    if (content_json == NULL || event_content == NULL) {
        return WS_PARSE_ERROR_NULL_INPUT;
    } 

    event_content->eventType = get_json_string(content_json, "eventType");
    if (event_content->eventType == NULL) {
        ESP_LOGW(TAG, "Missing or invalid 'eventType' field in EVENT content");
    }

    return WS_PARSE_OK;

}

// 解析Agent content对象
static ws_parse_result_t parse_agent_content(cJSON* content_json, ws_content_agent_t* agent_content) {
    if (content_json == NULL || agent_content == NULL) {
        return WS_PARSE_ERROR_NULL_INPUT;
    }
    
    // 解析roundld字段
    agent_content->roundld = get_json_string(content_json, "roundld");
    if (agent_content->roundld == NULL) {
        ESP_LOGW(TAG, "Missing or invalid 'roundld' field in Agent content");
    }
    
    // 解析role字段
    agent_content->role = get_json_string(content_json, "role");
    if (agent_content->role == NULL) {
        ESP_LOGW(TAG, "Missing or invalid 'role' field in Agent content");
    }
    
    // 解析content字段
    agent_content->content = get_json_string(content_json, "content");
    if (agent_content->content == NULL) {
        ESP_LOGW(TAG, "Missing or invalid 'content' field in Agent content");
    }
    
    return WS_PARSE_OK;
}

// 解析TTS content对象
static ws_parse_result_t parse_tts_content(cJSON* content_json, ws_content_tts_t* tts_content) {
    if (content_json == NULL || tts_content == NULL) {
        return WS_PARSE_ERROR_NULL_INPUT;
    }
    
    // 解析roundld字段
    tts_content->roundld = get_json_string(content_json, "roundld");
    if (tts_content->roundld == NULL) {
        ESP_LOGW(TAG, "Missing or invalid 'roundld' field in TTS content");
    }
    
    // 解析audioBase64字段
    tts_content->audioBase64 = get_json_string(content_json, "audioBase64");
    if (tts_content->audioBase64 == NULL) {
        ESP_LOGW(TAG, "Missing or invalid 'audioBase64' field in TTS content");
    }
    
    // 解析audioAue字段
    tts_content->audioAue = get_json_string(content_json, "audioAue");
    if (tts_content->audioAue == NULL) {
        ESP_LOGW(TAG, "Missing or invalid 'audioAue' field in TTS content");
    }
    
    // 解析audioDuration字段
    if (!get_json_int(content_json, "audioDuration", &tts_content->audioDuration)) {
        ESP_LOGW(TAG, "Missing or invalid 'audioDuration' field in TTS content");
        tts_content->audioDuration = 0;
    }
    
    // 解析finish字段
    if (!get_json_bool(content_json, "finish", &tts_content->finish)) {
        ESP_LOGW(TAG, "Missing or invalid 'finish' field in TTS content");
        tts_content->finish = false;
    }
    
    return WS_PARSE_OK;
}

ws_parse_result_t ws_protocol_parse_json(const char *json_str, ws_protocol_data_t *data) {
    if (json_str == NULL || data == NULL) {
        ESP_LOGE(TAG, "Invalid input parameters");
        return WS_PARSE_ERROR_NULL_INPUT;
    }
    
    // 初始化数据结构
    ws_protocol_init_data(data);
    
    // 解析JSON字符串
    cJSON *json = cJSON_Parse(json_str);
    if (json == NULL) {
        // ESP_LOGE(TAG, "Failed to parse JSON string");
        return WS_PARSE_ERROR_INVALID_JSON;
    }
    
    ws_parse_result_t result = WS_PARSE_OK;
    
    // 解析code字段（必需）
    if (!get_json_int(json, "code", &data->code)) {
        ESP_LOGE(TAG, "Missing or invalid 'code' field");
        result = WS_PARSE_ERROR_MISSING_FIELD;
        goto cleanup;
    }
    
    // 解析msg字段
    data->msg = get_json_string(json, "msg");
    if (data->msg == NULL) {
        // ESP_LOGW(TAG, "Missing or invalid 'msg' field");
    }
    
    // 解析requestId字段
    data->requestId = get_json_string(json, "requestId");
    if (data->requestId == NULL) {
        // ESP_LOGW(TAG, "Missing or invalid 'requestId' field");
    }
    
    // 解析contentType字段
    data->contentType = get_json_string(json, "contentType");
    if (data->contentType == NULL) {
        // ESP_LOGW(TAG, "Missing or invalid 'contentType' field");
    }
    
    // 解析uid字段
    data->uid = get_json_string(json, "uid");
    if (data->uid == NULL) {
        // ESP_LOGW(TAG, "Missing or invalid 'uid' field");
    }
    
    // 解析mid字段
    data->mid = get_json_string(json, "mid");
    if (data->mid == NULL) {
        // ESP_LOGW(TAG, "Missing or invalid 'mid' field");
    }
    
    // 解析content对象，根据contentType选择不同的解析方式
    cJSON *content_json = cJSON_GetObjectItem(json, "content");
    if (content_json != NULL && cJSON_IsObject(content_json)) {
        if (data->contentType != NULL) {
            if (strcmp(data->contentType, "ASR") == 0) {
                data->type = VOICE_WS_PROTOCOL_ASR;
                ws_parse_result_t content_result = parse_asr_content(content_json, &data->asr);
                if (content_result != WS_PARSE_OK) {
                    ESP_LOGW(TAG, "Failed to parse ASR content object");
                }
            } else if (strcmp(data->contentType, "EVENT") == 0) {
                data->type = VOICE_WS_PROTOCOL_EVENT;
                ws_parse_result_t content_result = parse_event_content(content_json, &data->event);
                if (content_result != WS_PARSE_OK) {
                    ESP_LOGW(TAG, "Failed to parse EVENT content object");
                }
            } else if (strcmp(data->contentType, "AGENT") == 0) {
                data->type = VOICE_WS_PROTOCOL_AGENT;
                ws_parse_result_t content_result = parse_agent_content(content_json, &data->agent);
                if (content_result != WS_PARSE_OK) {
                    ESP_LOGW(TAG, "Failed to parse Agent content object");
                }
            } else if (strcmp(data->contentType, "TTS") == 0) {
                data->type = VOICE_WS_PROTOCOL_TTS;
                ws_parse_result_t content_result = parse_tts_content(content_json, &data->tts);
                if (content_result != WS_PARSE_OK) {
                    ESP_LOGW(TAG, "Failed to parse TTS content object");
                }
            } else {
                data->type = VOICE_WS_PROTOCOL_NOTIFY;
                // ESP_LOGW(TAG, "Unknown contentType: %s", data->contentType);
            }
        } else {
            ESP_LOGW(TAG, "contentType is NULL, cannot determine content parsing method");
        }
    } else {
        ESP_LOGW(TAG, "Missing or invalid 'content' field");
    }
    
    // 解析时间戳字段
    if (!get_json_int64(json, "t", &data->t)) {
        ESP_LOGW(TAG, "Missing or invalid 't' field");
        data->t = 0;
    }
    
    // ESP_LOGI(TAG, "Successfully parsed JSON: code=%d, contentType=%s, requestId=%s", 
    //          data->code, 
    //          data->contentType ? data->contentType : "NULL",
    //          data->requestId ? data->requestId : "NULL");

cleanup:
    cJSON_Delete(json);
    
    // 如果解析失败，清理已分配的内存
    if (result != WS_PARSE_OK) {
        ws_protocol_free_data(data);
    }
    
    return result;
}

int ws_protocol_test_parse(void) {
    ESP_LOGI(TAG, "开始测试JSON解析功能...");
    
    // 测试ASR类型的JSON
    const char* test_asr_json = "{"
        "\"code\": 200,"
        "\"msg\": \"ASR success\","
        "\"requestId\": \"08ddd338-fd5b-4572-b03a-43974dc145db\","
        "\"contentType\": \"ASR\","
        "\"uid\": \"终端用户id\","
        "\"mid\": \"c673b518375a4c23aeab8cb8458994d6\","
        "\"content\": {"
            "\"text\": \"语音测试，给我个结果\","
            "\"textType\": \"IS_FINAL\","
            "\"lang\": \"普通话\""
        "},"
        "\"t\": 1745507675867"
    "}";
    
    ws_protocol_data_t data;
    ws_parse_result_t result = ws_protocol_parse_json(test_asr_json, &data);
    
    if (result == WS_PARSE_OK) {
        ESP_LOGI(TAG, "ASR JSON解析成功!");
        ESP_LOGI(TAG, "解析结果:");
        ESP_LOGI(TAG, "  code: %d", data.code);
        ESP_LOGI(TAG, "  msg: %s", data.msg ? data.msg : "NULL");
        ESP_LOGI(TAG, "  requestId: %s", data.requestId ? data.requestId : "NULL");
        ESP_LOGI(TAG, "  contentType: %s", data.contentType ? data.contentType : "NULL");
        ESP_LOGI(TAG, "  uid: %s", data.uid ? data.uid : "NULL");
        ESP_LOGI(TAG, "  mid: %s", data.mid ? data.mid : "NULL");
        ESP_LOGI(TAG, "  asr.text: %s", data.asr.text ? data.asr.text : "NULL");
        ESP_LOGI(TAG, "  asr.textType: %s", ws_protocol_text_type_to_str(data.asr.textType));
        ESP_LOGI(TAG, "  asr.lang: %s", data.asr.lang ? data.asr.lang : "NULL");
        ESP_LOGI(TAG, "  t: %lld", data.t);
        
        // 释放内存
        ws_protocol_free_data(&data);
        ESP_LOGI(TAG, "内存释放完成");
        
        return 0;
    } else {
        ESP_LOGE(TAG, "JSON解析失败，错误码: %d", result);
        return -1;
    }
}
