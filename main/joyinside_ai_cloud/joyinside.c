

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
#include "ws_connect.h"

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

extern bool chat_status_get();
extern void set_chat_exit_voice_num(int);
extern bool app_audio_asr_prompt(); 

extern void reset_chat_timer();

#define WS_FRAME_MAX (16*1024)

#define WSS_DISCONECT_TIMEOUT (30*60*1000)
#define JOYINSDIE_CONNECT_TIMEOUT_MS (5*1000)

extern int joyinside_cloud_tts_rb_reset();

struct joyinside {
    joyinside_cloud_event_cb event_cb;
    void *user_ptr;
    int status;

    audio_message_t *msg;
    esp_websocket_client_handle_t client;

    char *text_data;
    int text_data_len;

    char botid[64];
    char accesskey_id[64];
    char accesskey_secert[64];
    char device_token[64];

    joyinside_timer_t *timer;

    uint64_t bin_recv_count;
    uint64_t bin_send_count;

    ringbuf_handle_t rb;

    bool tts_complete;

    bool running;
};

struct joyinside *_g_joyinside = NULL;

//joyinside_timer_reset(_g_joyinside->timer, WSS_DISCONECT_TIMEOUT);

int joyinside_cloud_timer_stop()
{
    if (!_g_joyinside) {
        return JOYINSIDE_ERR_NOT_INIT;
    }
    return joyinside_timer_stop(_g_joyinside->timer);
}

enum {
    JOYINSIDE_CLOUD_TIMER_CONNECT_FLAG = 0,
    JOYINSIDE_CLOUD_TIMER_BOOK_FLAG = 1,
};

int joyinside_cloud_timer_reset(int flag)
{
    if (!_g_joyinside) {
        return JOYINSIDE_ERR_NOT_INIT;
    }
    int ms = 1;
    switch (flag) {
        case JOYINSIDE_CLOUD_TIMER_CONNECT_FLAG:
            joyinside_log_debug(">>>AI cloud reset wss");
            ms = WSS_DISCONECT_TIMEOUT;
            break;
        case JOYINSIDE_CLOUD_TIMER_BOOK_FLAG:
            ms = BOOK_PING_TIMEOUT;
        break;
    }
    return joyinside_timer_reset(_g_joyinside->timer, ms);
}

static void joyinside_cloud_timer_callback(joyinside_timer_t *timer, void *arg)
{
    if (joyinside_book_is_playing() || joyinside_book_is_download()) {
        if (!joyinside_cloud_is_connected()) {
            joyinside_cloud_connect();
        } else {
            joyinside_book_ping();
        }
        joyinside_cloud_timer_reset(JOYINSIDE_CLOUD_TIMER_BOOK_FLAG);
        return;
    } else {
        if (chat_status_get()) {
            joyinside_cloud_timer_reset(JOYINSIDE_CLOUD_TIMER_CONNECT_FLAG);
        }else {
            joyinside_cloud_disconnect();
        }
    }
}

#define T_EVENT                 "EVENT"
#define T_TTS                   "TTS"
#define T_ASR                   "ASR"
#define T_AGENT                 "AGENT"
#define T_ACTIVITY              "ACTIVITY"
#define T_PONG                  "PONG"
#define T_BOOK                  "AUDIO_BOOK"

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

typedef void (*process_func)(cJSON *obj);

typedef struct {
    char *name;
    process_func func;
}process_table_t;

char *get_botid()
{
    return _g_joyinside?_g_joyinside->botid:NULL;
}

char *get_dev_token()
{
    return _g_joyinside?_g_joyinside->device_token:NULL;
}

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
    printf("uri_params(%d): %s\n", strlen(uri_params), uri_params);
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
static void e_cfg_func(cJSON *eventData_obj)
{
    return;
}

static void e_chat_update_func(cJSON *eventData_obj)
{

}

static void e_agent_start_func(cJSON *eventData_obj)
{
    
    if (_g_joyinside) {
        //_g_joyinside->tts_complete = false;
    }
}

static void e_empty_content_func(cJSON *eventData_obj)
{

}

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

    _g_joyinside->tts_complete = false;
    //board_enable_output(true);
    //joyinside_log_debug("TTS_SENTENCE_START text is(%d): %s\n", strlen(text_obj->valuestring), text_obj->valuestring);
    joyinside_log_debug("TTS_SENTENCE_START text is: %s\n", text_obj->valuestring);

    protocol_write_tts_sentence((uint8_t *)text_obj->valuestring, text_len, NULL);
}

extern void chat_status_set(bool);
static void e_tts_complete_func(cJSON *eventData_obj)
{   
    _g_joyinside->tts_complete = true;
}

static void e_complete_func(cJSON *eventData_obj)
{

}

static void e_interrupted_func(cJSON *eventData_obj)
{
    joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_CHAT_INTERRUPT);
}
extern void audio_chat_exit(int);
static void e_chat_exit_func(cJSON *eventData_obj)
{
    audio_chat_exit(0);
}

static void e_call_end_func(cJSON *eventData_obj)
{
}
extern void protocol_write_emotion_text(uint8_t *data, uint16_t len, void *user_data);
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
    
    cJSON *data_obj = cJSON_GetObjectItem(eventData_obj, "data");
    if (!data_obj) {
        joyinside_log_warn("In skill event not find the eventData.data object.");
        return;
    }
    cJSON *args_obj = cJSON_GetObjectItem(data_obj, "args");
    if (!args_obj) {
        joyinside_log_warn("In skill event not find the eventData.data.args object.");
        return;
    }
    cJSON *emoiton_obj = cJSON_GetObjectItem(data_obj, "EMOTION");
    if (emoiton_obj && cJSON_IsString(emoiton_obj)) {
        int i = 0, emotion_count = sizeof(emotion_string)/sizeof(char*);
        for (i = 0; i < emotion_count; i ++) {
            if (strstr(emoiton_obj->valuestring, emotion_string[i])) {
                break;
            }
        }

        if (i < emotion_count) {
            protocol_write_emotion_text((uint8_t *)(emotion_string[i]), strlen(emotion_string[i]), NULL);
        } else {
            joyinside_log_err("The emotion(%s) not support in this, drop send to the mcu.", emoiton_obj->valuestring);
        }
    }


    return;
}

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

#define AUDIO_DECODE_SIZE (1024*8)
static unsigned char *__tts_decode_buf = NULL;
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

static void d_asr_func(cJSON *content_obj)
{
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

    joyinside_log_info("ASR(%d): %s", strlen(text_obj->valuestring), text_obj->valuestring);

    if (strstr(text_obj->valuestring, "你好东东") != NULL ||
        strstr(text_obj->valuestring, "我在呢") != NULL ||
        strstr(text_obj->valuestring, "我来了") != NULL) {
        joyinside_log_debug("The word is propmt world, drop it.");
        app_audio_play_reset();
        joyinside_cloud_chat_audio_finish();
        joyinside_cloud_chat_interrupt();
        return;
    }

    protocol_write_asr_text((uint8_t *)text_obj->valuestring, strlen(text_obj->valuestring), NULL);

    if (strncmp(textType_obj->valuestring, "IS_FINAL", strlen(textType_obj->valuestring)) == 0) {
        joyinside_log_info("ASR IS_FINAL");
        if (chat_status_get()) {
            //app_audio_asr_prompt();
            joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_CHAT_ASR);
            if (!chat_full_duplex_get()) {
                chat_capture_set(false);
            }
        }
    }
}

static void d_agent_func(cJSON *content)
{
}

static void d_activity_func(cJSON *content)
{

}

static void d_pong_func(cJSON *content)
{
}

#define ET_B_PLAY   "AUDIO_BOOK_PLAY"
#define ET_B_STOP   "AUDIO_BOOK_STOP"
#define ET_B_PANG   "AUDIO_BOOK_PANG"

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
            cJSON_GetStringValue(chapter_name_obj), chapter_id_obj,
            length_obj->valueint, progress_obj->valueint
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

static void b_pang_func(cJSON *eventData_obj)
{
    joyinside_log_info("recv th pang.");
}

const static process_table_t book_process_table[] = {
    {ET_B_PLAY,     b_play_func},
    {ET_B_STOP,     b_stop_func},
    {ET_B_PANG,     b_pang_func},    
};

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

const static process_table_t content_process_table[] = {
    {T_EVENT,       d_event_func},
    {T_TTS,         d_tts_func},
    {T_ASR,         d_asr_func},
    {T_AGENT,       d_agent_func},
    {T_ACTIVITY,    d_activity_func},
    {T_PONG,        d_pong_func},
    {T_BOOK,        d_book_func},
};

static void cloud_recv_process(cJSON *root)
{
    if (!root) {
        return;
    }
    char *json = cJSON_PrintUnformatted(root);
    if (json) {
        printf("cloud recv process:\n%s\n", json);
        cJSON_free(json);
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
        printf("WSS data: %s\n", data->data_ptr);
        break;
    }
}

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
            joyinside_log_err("WebSocket erroe event");
            joyinside_log_err("SSL err: %d", data->error_handle.esp_tls_last_esp_err);
            joyinside_log_err("SSL mbedtls err: %d", data->error_handle.esp_tls_stack_err);
            joyinside_log_err("SSL mbedtls flags: 0x%x", data->error_handle.esp_tls_cert_verify_flags);

            joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_CONNECT_ERR);
            break;

        case WEBSOCKET_EVENT_DISCONNECTED:
            joyinside_log_info("WebSocket disconnect");
            
        case WEBSOCKET_EVENT_CLOSED:
            joyinside_log_info("WebSocket cloesed.");
        case WEBSOCKET_EVENT_FINISH:
            joyinside_log_info("WebSocket client finished.");
            joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_DISCONNECT);
        default:
            break;
    }
}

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
    printf("WSS connect uri: %s\n", uri);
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

int joyinside_cloud_disconnect()
{   
    if ( !_g_joyinside || !_g_joyinside->client ) {
        return JOYINSIDE_ERR_FAIL;
    }
    esp_websocket_client_close(_g_joyinside->client, pdMS_TO_TICKS(5));
    return JOYINSIDE_ERR_OK;
}

int joyinside_cloud_is_connected()
{
    if (_g_joyinside && _g_joyinside->client && esp_websocket_client_is_connected(_g_joyinside->client)) {
        return 1;
    }
    return 0;
}

int joyinside_cloud_chat_update()
{
    return audio_init_event_send(NULL, _g_joyinside->msg);
}

int joyinside_cloud_chat_reset()
{
    audio_message_reset(_g_joyinside->msg);
    return 0;
}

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
        esp_websocket_client_destroy(_g_joyinside->client);
        free(_g_joyinside->client);
        _g_joyinside->client = NULL;
    }
    if (_g_joyinside->timer) {
        joyinside_timer_free(_g_joyinside->timer);
    }

    free(_g_joyinside);
    _g_joyinside = NULL;

}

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

void joyinside_cloud_chat_interrupt()
{
    if (joyinside_cloud_is_connected()) {
        audio_interrupt_send(NULL, _g_joyinside->msg);
    }
}

void joyinside_cloud_chat_audio_finish()
{
    if (joyinside_cloud_is_connected()) {
        audio_finish_event_send(NULL, _g_joyinside->msg);
    }
}

int joyinside_cloud_text_input(char *text)
{
    if (joyinside_cloud_is_connected()) {
        return audio_text_input_send(NULL, _g_joyinside->msg, text);
    }
    return -1;
}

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

static void tts_play_task(void *arg)
{
    (void)arg;
#define BUF_SIZE 512
    char *buf = malloc(BUF_SIZE);
    if (!buf) {
        joyinside_log_err("Failed to allocate audio buffer");
        vTaskDelete(NULL);
        return;
    }
    int ret = 0;
    int play_timeout_count = 0;
    while (_g_joyinside->running) {
        ret = rb_read(_g_joyinside->rb, buf, BUF_SIZE, pdMS_TO_TICKS(20));
        if (ret > 0) {
            if (chat_persistent_dialogue_get() > 0) {
                reset_chat_timer_by_persistent();
            } else {
                reset_chat_wakeup_timer();
            }
            app_audio_play((uint8_t *)buf, ret);
            //joyinside_log_debug("set single_play_timeout_count = %d", single_play_timeout_count);
            play_timeout_count = 0;
        } else {
            vTaskDelay(pdMS_TO_TICKS(20));
            if ( chat_status_get() && _g_joyinside->tts_complete == true) {
                if (play_timeout_count++ > 10 ) {    //(20+20)*10
                    play_timeout_count = 0;
                    if (!chat_full_duplex_get()) {
                        if (!chat_capture_get()) {
                            if (chat_persistent_dialogue_get() > 0) {
                                chat_capture_set(true);
                            }
                        }
                    }
                    _g_joyinside->tts_complete = false;
                    //board_enable_output(false);
                    reset_chat_timer_by_persistent();
                }
            } else {
                play_timeout_count = 0;
            }
            #if 0
            if (chat_status_get() && !chat_full_duplex_get()) {
                if (chat_capture_get() == false && _g_joyinside->tts_complete == true) {
                    //joyinside_log_debug("single_play_timeout_count = %d", single_play_timeout_count);
                    if (single_play_timeout_count++ > 10 ) {
                        single_play_timeout_count = 0;
                        reset_chat_timer_by_persistent();
                        if (chat_persistent_dialogue_get() > 0) {
                            chat_capture_set(true);
                        }
                    }
                } else {
                    //joyinside_log_debug("clear single_play_timeout_count = %d", single_play_timeout_count);
                    single_play_timeout_count = 0;
                    
                }
            }
            #endif
        }
    }
    vTaskDelete(NULL);
    return;
}

int joyinside_cloud_tts_rb_size()
{
    return _g_joyinside?(_g_joyinside->rb?rb_bytes_filled(_g_joyinside->rb):-1):-1;
}

int joyinside_cloud_tts_rb_reset()
{
    joyinside_log_debug(">>>>>>>>>>>>> Joyinside TTS audio clear.");
    return _g_joyinside?(_g_joyinside->rb?rb_reset(_g_joyinside->rb):-1):-1;
}

int joyinside_cloud_init(joyinside_cloud_event_cb statuscb, void *user_ptr)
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
            4 * 1024, NULL, 5, NULL, 1, MALLOC_CAP_SPIRAM) != pdPASS) {
                joyinside_log_err("Failed to create drain task");
    }

    _g_joyinside->event_cb = statuscb;
    _g_joyinside->user_ptr = user_ptr;

    esp_websocket_client_config_t ws_cfg = {
        .task_prio = 5,
        .task_stack = 10*1024,
        .buffer_size = 16*1024,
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


int joyinside_book_ping()
{
    if (_g_joyinside && _g_joyinside->msg) 
        return audio_message_book_ping(_g_joyinside->msg);
    
    return -1;
}
