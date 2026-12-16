/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

/**
 * @file joyinside.c
 * @brief JoyInside AI 云服务连接模块实现
 *
 * 本模块负责设备与 JoyInside AI 云端的 WebSocket 通信，是语音交互链路的核心：
 *  - 建立 / 维护 WSS 连接（JWT + HMAC 鉴权）
 *  - 解析云端下发的各类协议消息（EVENT / TTS / ASR / AGENT / ACTIVITY / PONG / AUDIO_BOOK）
 *  - 上行音频（OPUS/PCM）与下行 TTS 音频的收发
 *  - 有声书（AUDIO_BOOK）播放控制
 *  - 通过事件总线（joyinside_event）向应用层广播连接状态与业务事件
 *
 * 消息处理采用「分发表」模式：contentType -> 处理函数，eventType -> 处理函数，
 * 便于扩展新的协议类型而无需改动主流程。
 *
 * @copyright Copyright (c) 2025-2026 JD.com, Inc.
 * @license GPL-2.0-only
 */

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#include "esp_heap_caps.h"

#include "mbedtls/base64.h"

//#include "opus.h"

#include "esp_websocket_client.h"
#include "ws_params.h"
#include "joyinside_err.h"
#include "joyinside_log.h"
#include "esp_crt_bundle.h"
#include "joyinside.h"

#include "audio_message.h"
#include "dev_info.h"

#include "cJSON.h"

//#include "joyinside_player.h"

#include "audio.h"
#include "protocol.h"

#include "joyinside_timer.h"
#include "joyinside_time.h"

#include "joyinside_event.h"
#include "state.h"
#include "joyinside_book.h"

#include "joyinside_global.h"

#include "ringbuf.h"

#include "board.h"
#include "voiceprint.h"
#if CONFIG_TD_ENABLE_DEBUG_LOG
#include "lat_probe.h"
#include "esp_timer.h"
#endif

extern bool chat_status_get();
extern void set_chat_exit_voice_num(int);
extern bool app_audio_asr_prompt(); 

extern void reset_chat_timer();

/** @brief 单帧 WebSocket 文本/二进制最大长度（16KB） */
#define WS_FRAME_MAX (16*1024)

/** @brief WSS 空闲断连超时（30 分钟，毫秒） */
#define WSS_DISCONECT_TIMEOUT (30*60*1000)
/** @brief WSS 建连超时（5 秒，毫秒） */
#define JOYINSDIE_CONNECT_TIMEOUT_MS (5*1000)

extern int joyinside_cloud_tts_rb_reset();

typedef enum tts_status {
    TTS_STATE_NONE,
    TTS_STATE_START,
    TTS_STATE_COMPLETE,
}tts_status_t;

/**
 * @brief JoyInside 云连接上下文（单例，全局 _g_joyinside）
 */
struct joyinside {
    
    int status;                         /**< 当前连接状态（预留） */

    audio_message_t *msg;               /**< 音频消息封装（携带 mid / uid 等协议字段） */
    esp_websocket_client_handle_t client; /**< WebSocket 客户端句柄 */

    char *text_data;                    /**< 文本帧接收缓冲区（PSRAM） */
    int text_data_len;                  /**< 文本缓冲区当前有效字节数 */

    char botid[64];                     /**< 机器人/智能体 ID（鉴权参数） */
    char accesskey_id[64];              /**< 访问密钥 ID（鉴权参数） */
    char accesskey_secert[64];          /**< 访问密钥 Secret（鉴权参数，注意拼写应为 secret） */
    char device_token[64];              /**< 设备令牌（JWT） */

    joyinside_timer_t *timer;           /**< 连接保活/断连超时定时器 */

    uint64_t bin_recv_count;            /**< 已接收二进制音频字节数（统计） */
    uint64_t bin_send_count;            /**< 已发送二进制音频字节数（统计） */

    ringbuf_handle_t rb;                /**< 下行 TTS 音频环形缓冲（供播放任务消费） */

    tts_status_t tts_status;            /**< 当前 TTS 状态*/
    bool running;                       /**< 模块运行标志，控制 tts_play_task 退出 */
};

/** @brief JoyInside 云连接全局单例 */
struct joyinside *_g_joyinside = NULL;

//joyinside_timer_reset(_g_joyinside->timer, WSS_DISCONECT_TIMEOUT);

/**
 * @brief 停止云连接保活定时器
 * @return JOYINSIDE_ERR_OK 成功，JOYINSIDE_ERR_NOT_INIT 未初始化
 */
int joyinside_cloud_timer_stop()
{
    if (!_g_joyinside) {
        return JOYINSIDE_ERR_NOT_INIT;
    }
    return joyinside_timer_stop(_g_joyinside->timer);
}

/** @brief 云定时器用途枚举 */
enum {
    JOYINSIDE_CLOUD_TIMER_CONNECT_FLAG = 0, /**< WSS 空闲断连超时 */
    JOYINSIDE_CLOUD_TIMER_BOOK_FLAG = 1,    /**< 有声书 ping 保活超时 */
};

/**
 * @brief 重置云连接定时器（按用途选择超时时长）
 * @return JOYINSIDE_ERR_OK 成功，JOYINSIDE_ERR_NOT_INIT 未初始化
 */
int joyinside_cloud_timer_reset()
{
    if (!_g_joyinside || !_g_joyinside->timer) {
        return JOYINSIDE_ERR_NOT_INIT;
    }
    return joyinside_timer_reset(_g_joyinside->timer, WSS_DISCONECT_TIMEOUT);
}

/**
 * @brief 云连接定时器回调：处理 WSS 保活与断连
 *
 * 有声书播放/下载期间按 BOOK 周期 ping 保活；否则若处于对话状态则续期，
 * 空闲则主动断开 WSS 以节省资源。
 */
static void joyinside_cloud_timer_callback(joyinside_timer_t *timer, void *arg)
{
    if (chat_status_get()) {
        joyinside_cloud_timer_reset();
    }else {
        joyinside_cloud_disconnect();
    }
}

/** @brief 协议 contentType 取值（顶层消息类型） */
#define T_EVENT                 "EVENT"
#define T_TTS                   "TTS"
#define T_ASR                   "ASR"
#define T_AGENT                 "AGENT"
#define T_ACTIVITY              "ACTIVITY"
#define T_PONG                  "PONG"
#define T_BOOK                  "AUDIO_BOOK"

/** @brief EVENT 消息的 eventType 取值 */
#define ET_D_CFG_BOT            "CFG_BOT_EVENT"
#define ET_D_CHAT_UPDATED       "SERVER_VOICE_CHAT_UPDATED"
#define ET_D_AGENT_START        "CALL_AGENT_START_EVENT"
#define ET_D_EMPTY_CONTENT      "EMPTY_CONTENT"
#define ET_D_TTS_SENTENCE_START "TTS_SENTENCE_START"
#define ET_D_TTS_COMPLETE       "TTS_COMPLETE"
#define ET_D_COMPLETE           "COMPLETE"
#define ET_D_INTERRUPTED        "CALL_AGENT_INTERRUPTED"
#define ET_D_VOICE_CHAT_EXIT    "VOICE_CHAT_EXIT_EVENT"
#define ET_D_CALL_INTENT_END    "CALL_INTENT_END_EVENT"
#define ET_D_SKILL              "CALL_SKILL_EVENT"

/** @brief 消息处理函数原型：接收已解析的 JSON 对象 */
typedef void (*process_func)(cJSON *obj);

/** @brief 分发表条目：事件名 -> 处理函数 */
typedef struct {
    char *name;       /**< 事件名（contentType / eventType） */
    process_func func;/**< 对应的处理函数 */
}process_table_t;

/**
 * @brief 获取当前机器人/智能体 ID
 * @return botid 字符串指针，未初始化返回 NULL
 */
char *joyinside_botid_get()
{
    return _g_joyinside?_g_joyinside->botid:NULL;
}

/**
 * @brief 获取当前设备令牌（JWT）
 * @return device_token 字符串指针，未初始化返回 NULL
 */
char *joyinside_devtoken_get()
{
    return _g_joyinside?_g_joyinside->device_token:NULL;
}

/**
 * @brief 生成带鉴权参数的 WSS 连接 URI
 *
 * 通过 accesskey_id + accesskey_secret + botid 计算 HMAC 签名，拼接到
 * 固定云服务地址之后。返回的 URI 由调用方负责 free。
 *
 * @return 新分配的 URI 字符串，失败返回 NULL
 */
static char *generate_cloud_uri()
{
    char access_sign[33] = {0x00};
    if (!_g_joyinside || 
        (strlen(_g_joyinside->accesskey_id) == 0) || 
        (strlen(_g_joyinside->accesskey_secert) == 0) || 
        (strlen(_g_joyinside->botid) == 0) 
    ) {
        joyinside_log_err("generate_cloud_uri params error.");
        return NULL;
    }
#define CLOUD_VERSION "V2"
    char *uri_params = ws_generate_auth_params(_g_joyinside->accesskey_id, 
            _g_joyinside->accesskey_secert, _g_joyinside->botid, CLOUD_VERSION, access_sign);
    if (!uri_params) {
        joyinside_log_err("ws_generate_auth_params error.\n");
        return NULL;
    }
#define JOYINSIDE_CLOUD_URI "wss://joyinside.jd.com/soulmate/voiceCall/v4\0"
    // 注意：uri_params 含鉴权签名，禁止打印明文
    joyinside_log_debug("uri_params len: %d", strlen(uri_params));
    int uri_len = strlen(uri_params) + strlen(JOYINSIDE_CLOUD_URI) + 1;
    joyinside_log_debug(">>>>uri len : %d", uri_len);
    char *uri = (char *)malloc(uri_len);
    if (!uri) {
        joyinside_log_err("OOM at alloc joyinside cloud uri params.");
        free(uri_params);
        return NULL;
    }
    memset(uri, 0x00, uri_len);
    snprintf(uri, uri_len, "%s%s", JOYINSIDE_CLOUD_URI, uri_params);
    free(uri_params);

    return uri;
}

/* -----------------event message------ */
/* 以下为 EVENT 类消息的 eventType 处理函数，由 event_process_table 分发 */

/**
 * @brief CFG_BOT_EVENT：机器人配置事件（当前未使用）
 */
static void e_cfg_func(cJSON *eventData_obj)
{
    return;
}

/**
 * @brief SERVER_VOICE_CHAT_UPDATED：对话状态更新事件（当前未使用）
 */
static void e_chat_update_func(cJSON *eventData_obj)
{

}

/**
 * @brief CALL_AGENT_START_EVENT：智能体开始应答事件
 */
static void e_agent_start_func(cJSON *eventData_obj)
{
}

/**
 * @brief EMPTY_CONTENT：空内容事件（当前未使用）
 */
static void e_empty_content_func(cJSON *eventData_obj)
{

}

/**
 * @brief TTS_SENTENCE_START：TTS 单句开始事件
 *
 * 重置对话/唤醒定时器，并将待播报文本通过 UART 协议下发 MCU。
 */
static void e_tts_sentence_start_func(cJSON *eventData_obj)
{
    if (!eventData_obj) {
        joyinside_log_err("TTS_SENTENCE_START not the eventData obj, drop this mesage.");
        return;
    }

    if (chat_persistent_dialogue_get() > 0) {
        reset_chat_timer_by_persistent();
    } else {
        reset_chat_wakeup_timer();
    }

    cJSON *text_obj = cJSON_GetObjectItem(eventData_obj, "text");
    if (!text_obj || !cJSON_IsString(text_obj) || text_obj->valuestring == NULL) {
        joyinside_log_warn("The TTS_SENTENCE_START text is empty.");
        return;
    }
    int text_len = strlen(text_obj->valuestring);

    _g_joyinside->tts_status = TTS_STATE_START;
    //board_enable_output(true);
    //joyinside_log_debug("TTS_SENTENCE_START text is(%d): %s\n", strlen(text_obj->valuestring), text_obj->valuestring);
    joyinside_log_debug("TTS_SENTENCE_START text is: %s\n", text_obj->valuestring);

    protocol_write_tts_sentence((uint8_t *)text_obj->valuestring, text_len, NULL);
}

extern void chat_status_set(bool);
/**
 * @brief TTS_COMPLETE：TTS 播报完成事件，置位 tts_complete 标志
 */
static void e_tts_complete_func(cJSON *eventData_obj)
{   
    _g_joyinside->tts_status = TTS_STATE_COMPLETE;
}

/**
 * @brief COMPLETE：整轮对话完成事件（当前未使用）
 */
static void e_complete_func(cJSON *eventData_obj)
{

}

/**
 * @brief CALL_AGENT_INTERRUPTED：智能体被中断事件，广播中断事件
 */
static void e_interrupted_func(cJSON *eventData_obj)
{
    joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_CHAT_INTERRUPT);
}
extern void audio_chat_exit(int);
/**
 * @brief VOICE_CHAT_EXIT_EVENT：语音对话退出事件，触发音频退出
 */
static void e_chat_exit_func(cJSON *eventData_obj)
{
    _g_joyinside->tts_status = TTS_STATE_NONE;
    audio_chat_exit(0);
}

/**
 * @brief CALL_INTENT_END_EVENT：意图结束事件（当前未使用）
 */
static void e_call_end_func(cJSON *eventData_obj)
{
    //_g_joyinside->tts_status = TTS_STATE_NONE;
    //audio_chat_exit(0);
}


/**
 * @brief 技能 EXIT_CHAT：退出对话，重置 TTS 状态并触发音频退出
 */
static void e_call_skill_exit_chat(cJSON *data_obj)
{
    _g_joyinside->tts_status = TTS_STATE_NONE;
    audio_chat_exit(0);
}

/**
 * @brief 技能 CHECK_BATTERY：查询电量（当前未实现）
 */
static void e_call_skill_check_battery(cJSON *data_obj)
{

}
/**
 * @brief 技能 VOLUME_UP：音量增大（当前未实现）
 */
static void e_call_skill_volume_up(cJSON *data_obj)
{

}
/**
 * @brief 技能 VOLUME_DOWN：音量减小（当前未实现）
 */
static void e_call_skill_volume_down(cJSON *data_obj)
{

}
/**
 * @brief 技能 VOLUME_SET：设置音量（当前未实现）
 */
static void e_call_skill_volume_set(cJSON *data_obj)
{

}
/**
 * @brief 技能 VOLUME_MAX：音量最大（当前未实现）
 */
static void e_call_skill_volume_max(cJSON *data_obj)
{

}

/**
 * @brief 技能 VOLUME_MIN：音量最小（当前未实现）
 */
static void e_call_skill_volume_min(cJSON *data_obj)
{

}

extern void protocol_write_emotion_text(uint8_t *data, uint16_t len, void *user_data);
/**
 * @brief 技能 EMOTION：情绪表达
 *
 * 将云端下发的情绪字符串匹配本地支持的情绪词表，匹配成功后通过 UART
 * 协议下发 MCU 以驱动表情/动作；不支持的情绪仅记录错误日志。
 *
 * @param emotion_obj 情绪字符串（cJSON 字符串节点）
 */
static void e_call_skill_emotion(cJSON *emotion_obj)
{
    if (!emotion_obj || !cJSON_IsString(emotion_obj)) {
        return;
    }
    char *emotion_string[] = {
        "happy",                //开心
        "inquisitive",          //好奇
        "coquetry",             //撒娇
        "shy",                  //害羞
        "exciting",             //兴奋
        "expect",               //期待

        "peace",                //平静
        "anxious",              //担忧
        "sorrowful",            //悲伤
        "wronged",              //委屈
        "disappoint",           //失望
        "shock",                //震惊
        "sad",                  //伤心
        "confused",             //疑惑
        "hesitate",             //犹豫

        "angry",                //愤怒
        "fear",                 //恐惧
        "hate",                 //厌恶
        "blamed",               //谴责
        "sick",                 //厌倦
        "disdainful",           //鄙视
        
        "disagree",             //摇头
        "nod",                  //点头
    };

    int i = 0, emotion_count = sizeof(emotion_string)/sizeof(char*);
    for (i = 0; i < emotion_count; i ++) {
        if (strstr(emotion_obj->valuestring, emotion_string[i])) {
            break;
        }
    }

    if (i < emotion_count) {
        protocol_write_emotion_text((uint8_t *)(emotion_string[i]), strlen(emotion_string[i]), NULL);
    } else {
        joyinside_log_err("The emotion(%s) not support in this, drop send to the mcu.", emotion_obj->valuestring);
    }
}

/**
 * @brief 技能 OTHER：其他技能兜底处理
 *
 * 解析 eventData.data.args 对象，若其中含 EMOTION 字段则转交情绪处理。
 * 用于处理分发表未覆盖的通用技能指令。
 *
 * @param data_obj eventData.data 对象
 */
static void e_call_skill_other(cJSON *data_obj)
{
    cJSON *args_obj = cJSON_GetObjectItem(data_obj, "args");
    if (!args_obj || !cJSON_IsObject(args_obj)) {
        joyinside_log_warn("In skill event not find the eventData.data.args object.");
        return;
    }
    cJSON *emotion_obj = cJSON_GetObjectItem(data_obj, "EMOTION");
    if (emotion_obj && cJSON_IsString(emotion_obj)) {
        e_call_skill_emotion(emotion_obj);
    }
}

#define ET_SKILL_EXIT_CHAT      "EXIT_CHAT"
#define ET_SKILL_CHECK_BATTERY  "CHECK_BATTERY"
#define ET_SKILL_VOLUME_UP      "VOLUME_UP"
#define ET_SKILL_VOLUME_DOWN    "VOLUME_DOWN"
#define ET_SKILL_VOLUME_SET     "VOLUME_SET"
#define ET_SKILL_VOLUME_MAX     "VOLUME_MAX"
#define ET_SKILL_VOLUME_MIN     "VOLUME_MIN"

/** @brief EVENT 类消息的 eventType -> 处理函数分发表 */
const static process_table_t skill_event_process_table[] = {
    {ET_SKILL_EXIT_CHAT,        e_call_skill_exit_chat},
    {ET_SKILL_CHECK_BATTERY,    e_call_skill_check_battery},
    {ET_SKILL_VOLUME_UP,        e_call_skill_volume_up},
    {ET_SKILL_VOLUME_DOWN,      e_call_skill_volume_down},
    {ET_SKILL_VOLUME_SET,       e_call_skill_volume_set},
    {ET_SKILL_VOLUME_MAX,       e_call_skill_volume_max},
    {ET_SKILL_VOLUME_MIN,       e_call_skill_volume_min},
};

/**
 * @brief CALL_SKILL_EVENT：技能调用事件
 *
 * 解析 eventData.data.args.EMOTION 情绪字段，匹配本地支持的情绪词表后，
 * 通过 UART 协议下发 MCU 以驱动表情/动作。
 */
static void e_call_skill(cJSON *eventData_obj)
{
    if (!eventData_obj) {
        return;
    }
    /*
    "eventData": {
            "msg": "技能调用事件",
            "data": {
                "args": {
                    "EMOTION": "exciting_1"
                },
                "intentClassify": "其他指令"
            },
    */

    //printf("skill:\n%s\n", cJSON_Print(eventData_obj));

    cJSON *data_obj = cJSON_GetObjectItem(eventData_obj, "data");
    if (!data_obj || !cJSON_IsObject(data_obj)) {
        joyinside_log_warn("In skill event not find the eventData.data object.");
        return;
    }

    /* CALL_SKILL_EVENT 是通用技能通道，先按 intentClassify 路由声纹注册 */
    cJSON *intent_obj = cJSON_GetObjectItem(data_obj, "intentClassify");
    if (cJSON_IsString(intent_obj) && intent_obj->valuestring != NULL &&
        strcmp(intent_obj->valuestring, "声纹注册") == 0) {
        vp_on_skill_event(data_obj);
        return;
    }

    cJSON *instructions_obj = cJSON_GetObjectItem(data_obj, "instructions");
    if (!instructions_obj) {
        cJSON *intentCode_obj = cJSON_GetObjectItem(data_obj, "intentCode");
        if (intentCode_obj) {
            if (cJSON_IsString(intentCode_obj)) {
                int i = 0;    
                for (i = 0; i < sizeof(skill_event_process_table) / sizeof(process_table_t); i++) {
                    if ((strlen(skill_event_process_table[i].name) == strlen(intentCode_obj->valuestring)) &&
                        (strncmp(intentCode_obj->valuestring, skill_event_process_table[i].name, strlen(skill_event_process_table[i].name)) == 0)) {
                            joyinside_log_debug("skill_event_process_table %s process.", skill_event_process_table[i].name);
                            skill_event_process_table[i].func(data_obj);
                            break;
                    }
                }
            }
        } else {
            e_call_skill_other(data_obj);
        }
    } else {
        if (!cJSON_IsArray(instructions_obj)) {
            joyinside_log_err("instructions_obj not the array.");
            return;
        }
        cJSON *element = NULL;
        cJSON_ArrayForEach(element, instructions_obj) {
            cJSON *action_obj = cJSON_GetObjectItem(element, "action");
            if (!action_obj || !cJSON_IsString(action_obj)) {
                joyinside_log_warn("Not find the action or action isn't the string.");
                continue;
            }
            int i = 0;    
            for (i = 0; i < sizeof(skill_event_process_table) / sizeof(process_table_t); i++) {
                if ((strlen(skill_event_process_table[i].name) == strlen(action_obj->valuestring)) &&
                    (strncmp(action_obj->valuestring, skill_event_process_table[i].name, strlen(skill_event_process_table[i].name)) == 0)) {
                        joyinside_log_debug("skill_event_process_table action %s process.", skill_event_process_table[i].name);
                        skill_event_process_table[i].func(data_obj);
                        break;
                }
            }
        }
    }
    return;
}

/** @brief EVENT 类消息的 eventType -> 处理函数分发表 */
const static process_table_t event_process_table[] = {
    {ET_D_CFG_BOT,              e_cfg_func},
    {ET_D_CHAT_UPDATED,         e_chat_update_func},
    {ET_D_AGENT_START,          e_agent_start_func},
    {ET_D_EMPTY_CONTENT,        e_empty_content_func},
    {ET_D_TTS_SENTENCE_START,   e_tts_sentence_start_func},
    {ET_D_TTS_COMPLETE,         e_tts_complete_func},
    {ET_D_COMPLETE,             e_complete_func},
    {ET_D_INTERRUPTED,          e_interrupted_func},
    {ET_D_VOICE_CHAT_EXIT,      e_chat_exit_func},
    {ET_D_CALL_INTENT_END,      e_call_end_func},
    {ET_D_SKILL,                e_call_skill}
};

/**
 * @brief 处理 contentType=EVENT 的消息：按 eventType 分发到对应处理函数
 */
static void d_event_func(cJSON *content_obj)
{
    if (!content_obj) {
        joyinside_log_err("EVENT message not the content obj, drop this message.");
        return;
    }

    cJSON *type_obj = cJSON_GetObjectItem(content_obj, "eventType");
    if (!type_obj || !cJSON_IsString(type_obj) || type_obj->valuestring == NULL) {
        joyinside_log_debug("EVENT message not find eventType, drop this message.");
        return;
    }
    cJSON *event_data = cJSON_GetObjectItem(content_obj, "eventData");

    int i = 0;    
    for (i = 0; i < sizeof(event_process_table) / sizeof(process_table_t); i++) {
        if ((strlen(event_process_table[i].name) == strlen(type_obj->valuestring)) &&
            (strncmp(type_obj->valuestring, event_process_table[i].name, strlen(event_process_table[i].name)) == 0)) {
                joyinside_log_debug("event %s process.", event_process_table[i].name);
                event_process_table[i].func(event_data);
        }
    }
    return;
}

/** @brief TTS 音频 base64 解码缓冲区大小（8KB，PSRAM） */
#define AUDIO_DECODE_SIZE (1024*8)
/** @brief TTS base64 解码缓冲区（惰性分配，进程内复用） */
static unsigned char *__tts_decode_buf = NULL;
/**
 * @brief 处理 contentType=TTS 的消息：解码 audioBase64 音频数据
 *
 * @note 当前解码后未接入播放管线（原 opus 播放逻辑已注释），仅完成解码。
 */
static void d_tts_func(cJSON *audio_obj)
{
    if (!audio_obj) {
        joyinside_log_err("TTS not the content obj, drop this message.");
        return;
    }

    cJSON *audioBase64 = cJSON_GetObjectItem(audio_obj, "audioBase64");
    if (!audioBase64 || !cJSON_IsString(audioBase64) || audioBase64->valuestring == NULL) {
        joyinside_log_debug("Not find audioBase64.");
        return;
    }
    if (__tts_decode_buf == NULL) {
        __tts_decode_buf = (unsigned char *)heap_caps_malloc(AUDIO_DECODE_SIZE, MALLOC_CAP_SPIRAM);
        if (!__tts_decode_buf) {
            joyinside_log_err("OOM at alloc decode buffer int PSRAM.");
            return;
        }
        memset(__tts_decode_buf, 0x00, AUDIO_DECODE_SIZE);
    }
   
    int slen = strlen(audioBase64->valuestring);
    size_t dlen = 0;
    //joyinside_log_debug(">>>Start decode src len = %d", slen);
    int ret = mbedtls_base64_decode(__tts_decode_buf, AUDIO_DECODE_SIZE, &dlen, 
            (const unsigned char *)audioBase64->valuestring, slen); 
    if(ret == 0) {
        //joyinside_player_play_opus(__tts_decode_buf, dlen);
        //opus_decodec_frame(__tts_decode_buf, dlen);
    }

    return;
}

extern void protocol_write_asr_text(uint8_t *data, uint16_t len, void *user_data);

/**
 * @brief 处理 contentType=ASR 的消息：语音识别结果
 *
 * 重置对话定时器，过滤提示词（如"你好东东"），将识别文本下发 MCU；
 * 当 textType 为 IS_FINAL 时标记本轮识别完成并广播 ASR 事件。
 */
static void d_asr_func(cJSON *content_obj)
{
#if CONFIG_TD_ENABLE_DEBUG_LOG
    /* X 的终点：本条 JSON 已完整解析、刚进入本函数的时刻。
     * 用局部量而非静态量 —— d_asr_func 仅在 cJSON 解析成功后被调用，
     * 天然做到「一条 JSON 对应一个时刻」，不受 WS 粘包/分段影响。 */
    uint32_t t_parse_ms = lat_now_ms();
#endif
    //set_chat_timer(true);
    if (!content_obj) {
        joyinside_log_err("ASR not the content obj, drop this message.");
        return;
    }

    if (chat_persistent_dialogue_get() > 0) {
        reset_chat_timer_by_persistent();
    } else {
        reset_chat_wakeup_timer();
    }

    cJSON *textType_obj = cJSON_GetObjectItem(content_obj, "textType");
    if (!textType_obj || !cJSON_IsString(textType_obj) || !textType_obj->valuestring) {
        joyinside_log_err("ASR not find the textType filed.");
        return;
    }
    
    cJSON *text_obj = cJSON_GetObjectItem(content_obj, "text");
    if (!text_obj || !cJSON_IsString(text_obj) || !text_obj->valuestring || (strlen(text_obj->valuestring) == 0)) {
        joyinside_log_warn("The ASR text empty.");
        return;
    }
    _g_joyinside->tts_status = TTS_STATE_NONE;

    joyinside_log_info("ASR(%d): %s", strlen(text_obj->valuestring), text_obj->valuestring);

    if (strstr(text_obj->valuestring, "你好东东") != NULL ||
        strstr(text_obj->valuestring, "我在呢") != NULL ||
        strstr(text_obj->valuestring, "我来了") != NULL ||
        strstr(text_obj->valuestring, "你好,东东") != NULL ||
        strstr(text_obj->valuestring, "你好，东东") != NULL) {
        joyinside_log_debug("The word is propmt world, drop it.");
        app_audio_play_reset();
        joyinside_cloud_chat_audio_finish();
        joyinside_cloud_chat_interrupt();
        return;
    }

#ifdef CONFIG_VENDOR_HAOTAITAI
    if (strstr(text_obj->valuestring, "小好小好") != NULL ||
        strstr(text_obj->valuestring, "小好") != NULL ||
        strstr(text_obj->valuestring, "小好，小好") != NULL ||
        strstr(text_obj->valuestring, "小好,小好") != NULL ||
        strstr(text_obj->valuestring, "小，好小好") != NULL ||
        strstr(text_obj->valuestring, "消耗消耗") != NULL ||
        strstr(text_obj->valuestring, "消耗消") != NULL ||
        strstr(text_obj->valuestring, "消耗，消耗") != NULL ||
        strstr(text_obj->valuestring, "小号小号") != NULL ||
        strstr(text_obj->valuestring, "小号，小号") != NULL ||
        strstr(text_obj->valuestring, "小豪小豪") != NULL ||
        strstr(text_obj->valuestring, "小豪，小豪") != NULL ||
        strstr(text_obj->valuestring, "小好小，好") != NULL || 
        strstr(text_obj->valuestring, "选好选好") != NULL ||
        strstr(text_obj->valuestring, "想好想好") != NULL || 
        strstr(text_obj->valuestring, "小好小") != NULL) {
        joyinside_log_debug("The word is haotaitai propmt world, drop it.");
        app_audio_play_reset();
        joyinside_cloud_chat_audio_finish();
        joyinside_cloud_chat_interrupt();
        return;
    }
#endif

#ifdef CONFIG_VENDOR_TONGSHIJIE
    if (strstr(text_obj->valuestring, "小童小童") != NULL ||
        strstr(text_obj->valuestring, "小童，小童") != NULL ||
        strstr(text_obj->valuestring, "小童,小童") != NULL ||
        strstr(text_obj->valuestring, "晓彤晓彤") != NULL ||
        strstr(text_obj->valuestring, "晓彤，晓彤") != NULL) {
        joyinside_log_debug("The word is xiaotongxiaotong propmt world, drop it.");
        app_audio_play_reset();
        joyinside_cloud_chat_audio_finish();
        joyinside_cloud_chat_interrupt();
        return;
    }
#endif

    protocol_write_asr_text((uint8_t *)text_obj->valuestring, strlen(text_obj->valuestring), NULL);

    if (strcmp(textType_obj->valuestring, "IS_FINAL") == 0) {
        joyinside_log_info("ASR IS_FINAL");

#if CONFIG_TD_ENABLE_DEBUG_LOG
        lat_mark_asr_final(t_parse_ms);
#endif

        if (chat_status_get()) {
            //app_audio_asr_prompt();
            joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_CHAT_ASR);
            if (!chat_full_duplex_get()) {
                chat_capture_set(false);
            }
        }
    }
}

/**
 * @brief 处理 contentType=AGENT 的消息（当前未使用）
 */
static void d_agent_func(cJSON *content)
{
}

/**
 * @brief 处理 contentType=ACTIVITY 的消息（当前未使用）
 */
static void d_activity_func(cJSON *content)
{

}

/**
 * @brief 处理 contentType=PONG 的消息（当前未使用）
 */
static void d_pong_func(cJSON *content)
{
}

/** @brief AUDIO_BOOK 消息的 eventType 取值 */
#define ET_B_PLAY   "AUDIO_BOOK_PLAY"
#define ET_B_STOP   "AUDIO_BOOK_STOP"
#define ET_B_PANG   "AUDIO_BOOK_PANG"

/**
 * @brief AUDIO_BOOK_PLAY：有声书播放事件
 *
 * 解析书籍/章节/进度/音频 URL 等字段，触发有声书播放并广播播放事件。
 */
static void b_play_func(cJSON *eventData_obj)
{
    if (!eventData_obj) {
        return;
    }

    cJSON *id_obj = cJSON_GetObjectItem(eventData_obj, "bookId");
    if (!id_obj || !cJSON_IsString(id_obj) || id_obj->valuestring == NULL) {
        joyinside_log_warn("The bookId is empty.");
        //return;
    }

    cJSON *name_obj = cJSON_GetObjectItem(eventData_obj, "bookName");
    if (!name_obj || !cJSON_IsString(name_obj) || name_obj->valuestring == NULL) {
        joyinside_log_warn("The bookName is empty.");
        //return;
    }

    cJSON *chapter_obj = cJSON_GetObjectItem(eventData_obj, "chapter");
    if (!chapter_obj || !cJSON_IsString(chapter_obj) || chapter_obj->valuestring == NULL) {
        joyinside_log_warn("The chapter is empty.");
        //return;
    }

    cJSON *chapter_id_obj = cJSON_GetObjectItem(eventData_obj, "chapterId");
    if (!chapter_id_obj || !cJSON_IsString(chapter_id_obj) || chapter_id_obj->valuestring == NULL) {
        joyinside_log_warn("The chapter id is empty.");
        //return;
    }

    cJSON *chapter_name_obj = cJSON_GetObjectItem(eventData_obj, "chapterName");
    if (!chapter_name_obj || !cJSON_IsString(chapter_name_obj) || chapter_name_obj->valuestring == NULL) {
        joyinside_log_warn("The chapter name is empty.");
        //return;
    }

    cJSON *progress_obj = cJSON_GetObjectItem(eventData_obj, "progress");
    if (!progress_obj || !cJSON_IsNumber(progress_obj)) {
        joyinside_log_warn("The progress is empty.");
    }
    int progress = (int)cJSON_GetNumberValue(progress_obj);

    cJSON *length_obj = cJSON_GetObjectItem(eventData_obj, "totalLength");
    if (!length_obj || !cJSON_IsNumber(length_obj)) {
        joyinside_log_warn("The total length is empty.");
        //return;
    }
    int total_length = (int)cJSON_GetNumberValue(length_obj);

    cJSON *audio_url_obj = cJSON_GetObjectItem(eventData_obj, "audioURL");
    if (!audio_url_obj || !cJSON_IsString(audio_url_obj) || audio_url_obj->valuestring == NULL) {
        joyinside_log_warn("The audio url is empty.");
        return;
    }

    cJSON *image_url_obj = cJSON_GetObjectItem(eventData_obj, "imageURL");
    if (!image_url_obj || !cJSON_IsString(image_url_obj) || image_url_obj->valuestring == NULL) {
        joyinside_log_warn("The audio url is empty.");
    }

    cJSON *tts_obj = cJSON_GetObjectItem(eventData_obj, "includeTTS");
    if (!tts_obj || !cJSON_IsBool(tts_obj)) {
        joyinside_log_warn("The audio url is empty.");
        //return;
    }

    char *id = cJSON_GetStringValue(id_obj);
    char *chapter_id = cJSON_GetStringValue(chapter_id_obj);
    char *audio_url = cJSON_GetStringValue(audio_url_obj);

    joyinside_log_info("book play: %s(%s) %s(%s): %d - %d", 
            cJSON_GetStringValue(name_obj), id,
            cJSON_GetStringValue(chapter_name_obj), chapter_id,
            total_length, progress
    );
    
    audio_book_play(_g_joyinside->msg, id, chapter_id, audio_url, total_length, progress);

    //set_event(JOYINSIDE_CLOUD_BOOK_PLAY);
    joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_BOOK_PLAY);
    return;

}

static void b_stop_func(cJSON *eventData_obj)
{
    joyinside_log_debug(">>>>>>>>book stop1.");

    if (!eventData_obj) {
        joyinside_log_warn("Not the eventData obj.");
        return;
    }

    cJSON *id_obj = cJSON_GetObjectItem(eventData_obj, "bookId");
    if (!id_obj || !cJSON_IsString(id_obj) || id_obj->valuestring == NULL) {
        joyinside_log_warn("The stop bookId is empty.");
        return;
    }

    cJSON *chapter_id_obj = cJSON_GetObjectItem(eventData_obj, "chapterId");
    if (!chapter_id_obj || !cJSON_IsString(chapter_id_obj) || chapter_id_obj->valuestring == NULL) {
        joyinside_log_warn("The stop chapter id is empty.");
        return;
    }

    joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_BOOK_STOP);
    joyinside_log_debug(">>>>>>>>book stop.");
    return;
    
}

/**
 * @brief AUDIO_BOOK_PANG：有声书 ping 回应事件（当前仅记录日志）
 */
static void b_pang_func(cJSON *eventData_obj)
{
    joyinside_log_info("recv th pang.");
}

/** @brief AUDIO_BOOK 消息的 eventType -> 处理函数分发表 */
const static process_table_t book_process_table[] = {
    {ET_B_PLAY,     b_play_func},
    {ET_B_STOP,     b_stop_func},
    {ET_B_PANG,     b_pang_func},    
};

/**
 * @brief 处理 contentType=AUDIO_BOOK 的消息：按 eventType 分发到有声书处理函数
 */
static void d_book_func(cJSON *content_obj)
{
    if (!content_obj) {
        joyinside_log_err("EVENT message not the content obj, drop this message.");
        return;
    }

    cJSON *type_obj = cJSON_GetObjectItem(content_obj, "eventType");
    if (!type_obj || !cJSON_IsString(type_obj) || type_obj->valuestring == NULL) {
        joyinside_log_debug("EVENT message not find eventType, drop this message.");
        return;
    }
    cJSON *event_data = cJSON_GetObjectItem(content_obj, "eventData");

    int i = 0;    
    for (i = 0; i < sizeof(book_process_table) / sizeof(process_table_t); i++) {
        if ((strlen(book_process_table[i].name) == strlen(type_obj->valuestring)) &&
            (strncmp(type_obj->valuestring, book_process_table[i].name, strlen(book_process_table[i].name)) == 0)) {
                joyinside_log_debug("event %s process.", book_process_table[i].name);
                book_process_table[i].func(event_data);
        }
    }
    return;
}

/** @brief 顶层 contentType -> 处理函数分发表 */
const static process_table_t content_process_table[] = {
    {T_EVENT,       d_event_func},
    {T_TTS,         d_tts_func},
    {T_ASR,         d_asr_func},
    {T_AGENT,       d_agent_func},
    {T_ACTIVITY,    d_activity_func},
    {T_PONG,        d_pong_func},
    {T_BOOK,        d_book_func},
};

/**
 * @brief 处理云端下发的一条完整 JSON 消息
 *
 * 校验 code==200 与 contentType 字段，按 contentType 分发到对应处理函数，
 * 处理完毕后释放 root。
 *
 * @param root 已解析的 JSON 根对象（本函数负责其生命周期）
 */
static void cloud_recv_process(cJSON *root)
{
    if (!root) {
        return;
    }
    // 完整 JSON 含业务数据，仅按需 debug 打印，避免泄露
    char *json = cJSON_PrintUnformatted(root);
    if (json) {
        printf("cloud recv process:\n%s\n", json);
        cJSON_free(json);
    }

    /* 声纹 ACTIVITY 回执的 code 可能是 40401/40901 等非 200 值，必须在
     * cloud_recv_process 的 code 判定之前拦下来，否则回滚/降级逻辑永远拿不到回执。 */
    cJSON *vp_content_type = cJSON_GetObjectItem(root, "contentType");
    cJSON *vp_content_obj = cJSON_GetObjectItem(root, "content");
    if (cJSON_IsString(vp_content_type) && vp_content_type->valuestring != NULL &&
        strcmp(vp_content_type->valuestring, "EVENT") == 0 &&
        cJSON_IsObject(vp_content_obj) &&
        cJSON_GetObjectItem(vp_content_obj, "activityType") != NULL) {
        if (vp_on_activity_reply(root) == 1) {
            joyinside_log_debug("voiceprint activity reply processed.");
            goto audio_process_end;
        }
    }

    cJSON *code = cJSON_GetObjectItem(root, "code");
    if (!code || !cJSON_IsNumber(code)) {
        joyinside_log_debug("Not find code.");
        goto audio_process_end;
    }
    if (code->valueint != 200) {
        joyinside_log_debug("code is't 200, it's: %d", code->valueint);
        goto audio_process_end;
    }


    cJSON *content_type_obj = cJSON_GetObjectItem(root, "contentType");
    if (!content_type_obj || !cJSON_IsString(content_type_obj) || content_type_obj->valuestring == NULL) {
        joyinside_log_err("Not find contentType, dorp this message.");
        goto audio_process_end;
    }

    cJSON *content_obj = cJSON_GetObjectItem(root, "content");    
    int i;
    for ( i = 0; i < sizeof(content_process_table) / sizeof(process_table_t); i ++) {
        #if 0
        joyinside_log_debug("content_process_table[%d].name = %s, content_type_obj->valuestring = %s", 
            i, content_process_table[i].name, content_type_obj->valuestring);
        #endif
        if ((strlen(content_process_table[i].name) == strlen(content_type_obj->valuestring)) &&
            (strncmp(content_process_table[i].name, content_type_obj->valuestring, strlen(content_type_obj->valuestring)) == 0)) {
            joyinside_log_debug("content obj %s to process.", content_process_table[i].name);
            content_process_table[i].func(content_obj);
            break;
        }
    }

audio_process_end:

    if (root) {
        cJSON_Delete(root);
    }
}

/**
 * @brief WebSocket 数据帧处理入口
 *
 * 文本帧：累积到 text_data 缓冲，按 JSON 边界逐条解析并分发；
 * 二进制帧：写入 TTS 环形缓冲供播放任务消费；
 * 控制帧（ping/pong/close）仅记录日志。
 *
 * @param data WebSocket 事件数据
 */
static void joyinside_ws_data_process(esp_websocket_event_data_t *data)
{
    switch(data->op_code) {
    case 0x00: //continue frame
        break;
    case WS_TRANSPORT_OPCODES_TEXT: //text frame, 0x01
        //WS_TRANSPORT_OPCODES_TEXT
        if (data->payload_len > WS_FRAME_MAX) {
            joyinside_log_warn("The ws binary frame too large(%d > %d), drop it.", data->payload_len, WS_FRAME_MAX);
            return;
        }
        if ((data->data_len + _g_joyinside->text_data_len) >= WS_FRAME_MAX) {
            joyinside_log_warn("The recv json to large, drop some data.");
            _g_joyinside->text_data_len = 0;
            return;
        }

        memcpy(_g_joyinside->text_data + _g_joyinside->text_data_len, data->data_ptr, data->data_len );
        _g_joyinside->text_data_len += data->data_len;
        _g_joyinside->text_data[_g_joyinside->text_data_len] = '\0';

        char *parse_ptr = NULL;
        while (1) {
            cJSON *root_obj = cJSON_ParseWithOpts((const char *)_g_joyinside->text_data, (const char **)&parse_ptr, 1);
            if (root_obj) {
                cloud_recv_process(root_obj);
                _g_joyinside->text_data_len -= (parse_ptr - _g_joyinside->text_data);
                //joyinside_log_debug("<<<<<<buf_ptr = %d\n", buf_ptr);
                if (_g_joyinside->text_data_len > 0) {
                    memmove(_g_joyinside->text_data, parse_ptr, _g_joyinside->text_data_len);
                } else {
                    //joyinside_log_debug(">>>>> data all process.");
                    break;
                }                    
            } else {
                if (_g_joyinside->text_data_len == WS_FRAME_MAX) {
                    _g_joyinside->text_data_len = 0;
                }
                joyinside_log_debug(">>>>> Parse json str is't json");
                break;
            }
        }
        break;
    case WS_TRANSPORT_OPCODES_BINARY: //0x02: //bin frame
        {
#if CONFIG_TD_ENABLE_DEBUG_LOG
            /* Y 的终点：本轮首个 TTS binary 帧抵达。
             * 取在 rb_write 之前 —— rb 满时的死等属下游播放节奏，不计入 Y。 */
            lat_mark_tts_bin();
#endif
            #if 0
            if (data->payload_len > WS_FRAME_MAX) {
                joyinside_log_warn("The ws binary frame too large(%d > %d).", data->payload_len, WS_FRAME_MAX);
            }
            #endif
            int w = 0, r = 0;
            while (w < data->data_len) {
                //app_audio_play(data->data_ptr, data->data_len);
                r = rb_write(_g_joyinside->rb, (char *)data->data_ptr + w, data->data_len - w, pdMS_TO_TICKS(30));
                if ( r < 0) {
                    if (r == RB_TIMEOUT) {
                        continue;
                    } else {
                        break;
                    }
                } else if ( r == 0 ){
                    vTaskDelay(pdMS_TO_TICKS(30));
                    continue;
                }
                w += r;
            }
            _g_joyinside->bin_recv_count += data->data_len;
        }
        break;        
    case WS_TRANSPORT_OPCODES_PING: //0x09: //ping
        joyinside_log_info("Recv the ping frame.");
        break;
    case WS_TRANSPORT_OPCODES_PONG: //0x0A: //pong
        joyinside_log_info("Recv the pong frame.");
        break;
    case 0x08://close
        joyinside_log_info("Recv the joyinside close frame.");
        break;
    default:
        joyinside_log_debug("WSS unknown opcode: 0x%x", data->op_code);
        break;
    }
}

/**
 * @brief WebSocket 客户端事件回调
 *
 * 将底层连接事件（连接/数据/错误/断开/关闭/结束）映射为 JoyInside 事件，
 * 通过 joyinside_set_event 广播给应用层。
 *
 * @param handler_args 注册时传入的参数
 * @param event_base   事件基（未使用）
 * @param event_id     WebSocket 事件 ID
 * @param event_data   事件数据（esp_websocket_event_data_t）
 */
static void joyinside_event_handler(void *handler_args, esp_event_base_t event_base,
                                  int32_t event_id, void *event_data)
{
    esp_websocket_event_data_t *data = (esp_websocket_event_data_t *)event_data;
    
    switch (event_id) {
        case WEBSOCKET_EVENT_CONNECTED:
            joyinside_log_info("WebSocket已连接");
            joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_CONNECTED);
            break;
         case WEBSOCKET_EVENT_DATA:
            joyinside_ws_data_process(data);
            break;

            
        case WEBSOCKET_EVENT_ERROR:
            joyinside_log_err("WebSocket error event");
            joyinside_log_err("SSL err: %d", data->error_handle.esp_tls_last_esp_err);
            joyinside_log_err("SSL mbedtls err: %d", data->error_handle.esp_tls_stack_err);
            joyinside_log_err("SSL mbedtls flags: 0x%x", data->error_handle.esp_tls_cert_verify_flags);

            joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_CONNECT_ERR);
            break;

        case WEBSOCKET_EVENT_DISCONNECTED:
            joyinside_log_info("WebSocket disconnected");
            joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_DISCONNECT);
            break;

        case WEBSOCKET_EVENT_CLOSED:
            joyinside_log_info("WebSocket closed.");
            joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_DISCONNECT);
            break;

        case WEBSOCKET_EVENT_FINISH:
            joyinside_log_info("WebSocket client finished.");
            joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_DISCONNECT);
            break;

        default:
            break;
    }
}

/**
 * @brief 建立与 JoyInside AI 云端的 WSS 连接
 *
 * 依次完成：时间校验 -> 连接状态检查 -> 鉴权参数加载（accesskey/botid/device_token）
 * -> 生成签名 URI -> 启动 WebSocket 客户端。
 *
 * @return JOYINSIDE_ERR_OK 成功；JOYINSIDE_ERR_NOT_INIT 未初始化；
 *         JOYINSIDE_ERR_INVALID_ARG 参数/时间无效；JOYINSIDE_ERR_BUSY 已连接；
 *         JOYINSIDE_ERR_FAIL 启动失败
 */
int joyinside_cloud_connect()
{
    if (!_g_joyinside || !_g_joyinside->client) {
        joyinside_log_err("The joyinside infomation not init.");
        return JOYINSIDE_ERR_NOT_INIT;
    }

#define TIMESTAMP_IN_2025_5_23  1747929600
    if (joyinside_get_timestamp_sec() < TIMESTAMP_IN_2025_5_23) {
        //time is left 2025.5.23 10:00:00
        joyinside_log_warn("The joyinside time is left 2025.5.23.");
        return JOYINSIDE_ERR_INVALID_ARG;
    }

    if ( joyinside_cloud_is_connected() ) {
        joyinside_log_debug("The joyinside cloud alread connected.");
        return JOYINSIDE_ERR_BUSY;
    }

    if (strlen(_g_joyinside->accesskey_id) == 0) {
        if ((get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID, 
            _g_joyinside->accesskey_id, sizeof(_g_joyinside->accesskey_id)) != JOYINSIDE_OK) &&
            (strlen(_g_joyinside->accesskey_id) == 0)) {
            joyinside_log_err("Get acceskey_id failed.");
            return JOYINSIDE_ERR_INVALID_ARG;
        }
    }

    if (strlen(_g_joyinside->accesskey_secert) == 0) {
        if ((get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT, 
                _g_joyinside->accesskey_secert, sizeof(_g_joyinside->accesskey_secert)) != JOYINSIDE_OK) &&
            (strlen(_g_joyinside->accesskey_secert) == 0)) {
            joyinside_log_err("Get accesskey_secert failed.");
            return JOYINSIDE_ERR_INVALID_ARG;
        }
    }

    if (strlen(_g_joyinside->botid) == 0) {
        if ((get_info_by_key(JOYINSIDE_KV_JOYINSIDE_BOTID, 
                _g_joyinside->botid, sizeof(_g_joyinside->botid)) != JOYINSIDE_OK) &&
            (strlen(_g_joyinside->botid) == 0)){
            joyinside_log_err("Get botid failed.");
            return JOYINSIDE_ERR_INVALID_ARG;
        }
    }

    if (strlen(_g_joyinside->device_token) == 0) {
        if ((get_info_by_key(JOYINSIDE_KV_DEVICETOKEN, 
                _g_joyinside->device_token, sizeof(_g_joyinside->device_token)) != JOYINSIDE_OK) &&
            (strlen(_g_joyinside->device_token) == 0)){
            joyinside_log_err("Get device_token failed.");
            return JOYINSIDE_ERR_INVALID_ARG;
        }
    }

    char *uri = generate_cloud_uri();
    if (!uri) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    // 连接 URI 含鉴权签名，禁止打印明文
    joyinside_log_debug("WSS connect uri generated.");
    if (esp_websocket_client_set_uri(_g_joyinside->client, uri ) != ESP_OK) {
        free(uri);
        return JOYINSIDE_ERR_INVALID_ARG;
    }

    // 启动WebSocket客户端
    if (esp_websocket_client_start(_g_joyinside->client) != ESP_OK) {
        free(uri);
        return JOYINSIDE_ERR_FAIL;
    }
    free(uri);

    joyinside_log_info("WebSocket客户端初始化成功");

    return JOYINSIDE_ERR_OK;
}

/**
 * @brief 断开与 JoyInside AI 云端的 WSS 连接
 * @return JOYINSIDE_ERR_OK 成功，JOYINSIDE_ERR_FAIL 未初始化
 */
int joyinside_cloud_disconnect()
{   
    if ( !_g_joyinside || !_g_joyinside->client ) {
        return JOYINSIDE_ERR_FAIL;
    }
    esp_websocket_client_close(_g_joyinside->client, pdMS_TO_TICKS(5));
    return JOYINSIDE_ERR_OK;
}

/**
 * @brief 查询 WSS 是否处于已连接状态
 * @return 1 已连接，0 未连接/未初始化
 */
int joyinside_cloud_is_connected()
{
    if (_g_joyinside && _g_joyinside->client && esp_websocket_client_is_connected(_g_joyinside->client)) {
        return 1;
    }
    return 0;
}

/**
 * @brief 发送对话初始化事件（通知云端开始新一轮对话）
 * @return 0 成功，非 0 失败
 */
int joyinside_cloud_chat_update()
{
    return audio_init_event_send(NULL, _g_joyinside->msg);
}

/**
 * @brief 重置音频消息状态（清空 mid 等协议字段）
 * @return 0 成功
 */
int joyinside_cloud_chat_reset()
{
    audio_message_reset(_g_joyinside->msg);
    return 0;
}

/**
 * @brief 释放 JoyInside 云连接模块资源
 *
 * 断开连接，释放文本缓冲、WebSocket 客户端、定时器及全局上下文。
 */
void joyinside_cloud_deinit()
{
    if (!_g_joyinside) {
        return;
    }
    joyinside_cloud_disconnect();

    if (_g_joyinside->text_data) {
        free(_g_joyinside->text_data);
    }

    if (_g_joyinside->client) {
        // esp_websocket_client_destroy 内部已释放句柄，无需再 free
        esp_websocket_client_destroy(_g_joyinside->client);
        _g_joyinside->client = NULL;
    }
    if (_g_joyinside->timer) {
        joyinside_timer_free(_g_joyinside->timer);
    }

    // 释放 TTS 解码缓冲区，避免 PSRAM 泄漏
    if (__tts_decode_buf) {
        heap_caps_free(__tts_decode_buf);
        __tts_decode_buf = NULL;
    }

    free(_g_joyinside);
    _g_joyinside = NULL;

}

/**
 * @brief 通过 WebSocket 发送文本帧（循环直至全部发送或失败）
 * @param text 文本数据
 * @param len  数据长度
 * @return JOYINSIDE_OK 全部发送成功，JOYINSIDE_ERR_FAIL 发送失败
 */
int joyinside_ws_write_text(unsigned char *text, int len)
{
    int r = 0, s = 0;
    while (s < len) {
        r = esp_websocket_client_send_text(_g_joyinside->client, (const char *)text+s, len-s, pdMS_TO_TICKS(6000));
        if (r <= 0) {
            break;
        }
        s += r;
    }
    if ( s == len ) {
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
}

/**
 * @brief 通过 WebSocket 发送二进制帧（循环直至全部发送或失败）
 * @param bin 二进制数据
 * @param len 数据长度
 * @return JOYINSIDE_OK 全部发送成功，JOYINSIDE_ERR_FAIL 发送失败
 */
int joyinside_ws_write_bin(unsigned char *bin, int len)
{
    int r = 0, s = 0;
    while (s < len) {
        r = esp_websocket_client_send_bin(_g_joyinside->client, (const char *)bin+s, len-s, pdMS_TO_TICKS(6000));
        if (r <= 0) {
            break;
        }
        s += r;
    }
    if ( s == len ) {
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
}

/**
 * @brief 发送对话中断事件（打断当前智能体应答）
 */
void joyinside_cloud_chat_interrupt()
{
    if (joyinside_cloud_is_connected()) {
        audio_interrupt_send(NULL, _g_joyinside->msg);
    }
}

/**
 * @brief 发送音频结束事件（上行音频采集结束）
 */
void joyinside_cloud_chat_audio_finish()
{
    if (joyinside_cloud_is_connected()) {
        audio_finish_event_send(NULL, _g_joyinside->msg);
    }
}

/**
 * @brief 发送文本输入（以文本方式参与对话）
 * @param text 待发送文本
 * @return 0 成功，-1 未连接/失败
 */
int joyinside_cloud_text_input(char *text)
{
    if (joyinside_cloud_is_connected()) {
        return audio_text_input_send(NULL, _g_joyinside->msg, text);
    }
    return -1;
}

/**
 * @brief 请求云端将文本合成为语音（TTS）
 *
 * 先打断当前应答，再发送 TTS 请求。
 *
 * @param text 待合成文本
 * @return 0 成功，-1 未连接/失败
 */
int joyinside_cloud_text_to_speech(char *text)
{
    if (! joyinside_cloud_is_connected()) {
        return -1;
    }    
    joyinside_cloud_chat_interrupt();

    if (audio_text_to_speech(NULL, _g_joyinside->msg, text) == 0) {
        return 0;
    } 
    return -1;
}

/**
 * @brief TTS 播放任务：从环形缓冲读取下行音频并播放
 *
 * 持续消费 rb 中的音频数据；播放期间重置对话/唤醒定时器；
 * TTS 完成后按超时逻辑处理非全双工下的采集恢复。
 */
static void tts_play_task(void *arg)
{
    (void)arg;
#define BUF_SIZE 512
    char *buf = malloc(BUF_SIZE);
    if (!buf) {
        joyinside_log_err("Failed to allocate audio buffer");
        vTaskDeleteWithCaps(NULL);
        return;
    }
    int ret = 0;
    int play_timeout_count = 20;
    while (_g_joyinside->running) {
        ret = rb_read(_g_joyinside->rb, buf, BUF_SIZE, pdMS_TO_TICKS(20));
        if (ret > 0) {
            if (chat_persistent_dialogue_get() > 0) {
                reset_chat_timer_by_persistent();
            } else {
                reset_chat_wakeup_timer();
            }
            if (audio_enable_get() && speaker_enable_get()) {
                board_enable_output(true);
            }
            app_audio_play((uint8_t *)buf, ret);
            //joyinside_log_debug("set single_play_timeout_count = %d", single_play_timeout_count);
            play_timeout_count = 0;
        } else {
            vTaskDelay(pdMS_TO_TICKS(20));
            if (_g_joyinside->tts_status == TTS_STATE_START ) {
                continue;
            }

            // > 10 is the timeout, so not the data just continue;
            if (play_timeout_count > 10 ) {
                continue;
            }
            play_timeout_count ++; 
            if (play_timeout_count <= 10) {
                continue;
            }
            //play_timeout_count == 11
            if (!joyinside_book_is_playing() && !app_audio_promppt_playing_get()) {
                joyinside_log_debug(">>>>>> TTS play end. mute the speaker output.");
                board_enable_output(false);
            }

            if (chat_status_get() && !chat_full_duplex_get()) {
                if (!chat_capture_get()) {
                    if (chat_persistent_dialogue_get() > 0) {
                        joyinside_log_debug(">>>Capture set true: %d", chat_persistent_dialogue_get());
                        chat_capture_set(true);
                    }
                }
            }
        }
    }
    vTaskDeleteWithCaps(NULL);
    return;
}

/**
 * @brief 查询 TTS 环形缓冲当前已填充字节数
 * @return 已填充字节数，未初始化返回 -1
 */
int joyinside_cloud_tts_rb_size()
{
    return _g_joyinside?(_g_joyinside->rb?rb_bytes_filled(_g_joyinside->rb):-1):-1;
}

/**
 * @brief 清空 TTS 环形缓冲（丢弃未播放的音频）
 * @return 0 成功，未初始化返回 -1
 */
int joyinside_cloud_tts_rb_reset()
{
    joyinside_log_debug(">>>>>>>>>>>>> Joyinside TTS audio clear.");
    return _g_joyinside?(_g_joyinside->rb?rb_reset(_g_joyinside->rb):-1):-1;
}

/**
 * @brief 初始化 JoyInside 云连接模块（单例）
 *
 * 分配上下文，创建保活定时器、TTS 环形缓冲、TTS 播放任务、
 * WebSocket 客户端及文本接收缓冲，并注册事件回调。
 *
 * @param statuscb 连接/业务事件回调
 * @param user_ptr 回调透传指针
 * @return JOYINSIDE_ERR_OK 成功；JOYINSIDE_ERR_FAIL 重复初始化；
 *         JOYINSIDE_ERR_NO_MEM 内存不足
 */
int joyinside_cloud_init()
{   
    if (_g_joyinside) {
        return JOYINSIDE_ERR_FAIL;
    }
    _g_joyinside = (struct joyinside *)malloc(sizeof(struct joyinside));
    if (!_g_joyinside) {
        joyinside_log_err("OOM at alloc joyinside handler.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    memset(_g_joyinside, 0x00, sizeof(struct joyinside));

    _g_joyinside->timer = joyinside_timer_create("Ai_cloud", 0, joyinside_cloud_timer_callback, NULL);
    if (!_g_joyinside->timer) {
        joyinside_log_err("Create joyinside timer error.");
        joyinside_cloud_deinit();
        return JOYINSIDE_ERR_NO_MEM;
    }
    _g_joyinside->running = true;

#define TTS_RB_SIZE (1024*1024)
    _g_joyinside->rb = rb_create(TTS_RB_SIZE, 1);
    if (!_g_joyinside->rb) {
        joyinside_log_err("tts rb create error.");
        joyinside_cloud_deinit();
        return JOYINSIDE_ERR_NO_MEM;
    }

    if (xTaskCreatePinnedToCoreWithCaps(tts_play_task, "tts_play", 
            4 * 1024, NULL, 10, NULL, 1, MALLOC_CAP_SPIRAM) != pdPASS) {
                joyinside_log_err("Failed to create drain task");
    }

    esp_websocket_client_config_t ws_cfg = {
        .task_prio = 5,
        .task_stack = 10*1024,
        .buffer_size = 2*1024,
        .ping_interval_sec = 10,
        .pingpong_timeout_sec = 3*60,
        .disable_auto_reconnect = true,
        .network_timeout_ms = JOYINSDIE_CONNECT_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        //.transport = WEBSOCKET_TRANSPORT_OVER_SSL,
    };

    _g_joyinside->client = esp_websocket_client_init(&ws_cfg);
    if (!_g_joyinside->client) {
        joyinside_log_err("Create joyinside websocket error.");
        joyinside_cloud_deinit();
        return JOYINSIDE_ERR_FAIL;
    }

    _g_joyinside->text_data = heap_caps_malloc(WS_FRAME_MAX, MALLOC_CAP_SPIRAM);
    if (!_g_joyinside->text_data) {
        joyinside_cloud_deinit();
        joyinside_log_err("OOM at alloc text buffer");
        joyinside_cloud_deinit();
        return JOYINSIDE_ERR_FAIL;
    }

    if (!_g_joyinside->msg) {
        _g_joyinside->msg = audio_message_create(did_get());
        if (!_g_joyinside->msg) {
            joyinside_log_err("audio_message_create failed.\n");
            joyinside_cloud_deinit();
            return JOYINSIDE_ERR_FAIL;
        }
    }
    
    // 注册事件处理函数
    if (esp_websocket_register_events(_g_joyinside->client, WEBSOCKET_EVENT_ANY, joyinside_event_handler, NULL) != ESP_OK) {
        joyinside_cloud_deinit();
        return JOYINSIDE_ERR_FAIL;
    }

    return JOYINSIDE_ERR_OK;
}


/**
 * @brief 发送有声书 ping 保活消息
 * @return 0 成功，-1 未初始化/失败
 */
int joyinside_book_ping()
{
    if (_g_joyinside && _g_joyinside->msg) 
        return audio_message_book_ping(_g_joyinside->msg);
    
    return -1;
}
