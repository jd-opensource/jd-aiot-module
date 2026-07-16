

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#include "esp_heap_caps.h"
#include "esp_log.h"       // 诊断埋点: esp_log_level_set / ESP_LOG_DEBUG
#include "esp_timer.h"     // 诊断埋点: esp_timer_get_time
#include "lwip/stats.h"    // 诊断路2: lwip_stats.tcp.xmit/recv, 看TCP层是否真在收发段(需 CONFIG_LWIP_STATS)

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

#include "cias_uart_codec.h"

#define JOYINSDIE_CONNECT_TIMEOUT_MS (5*1000)

#define WS_FRAME_MAX (24*1024 + 512)

#define WEBSOCKET_EVENT_ID  (0x01 << 0)
#define AUDIO_SEND_EVENT_ID (0x01 << 1)

#define WSS_DISCONECT_TIMEOUT (30*60*1000)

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

    EventGroupHandle_t event;

    TaskHandle_t send_task_hander;

    int running;

    // 会话就绪标志: 仅当收到 SERVER_VOICE_CHAT_UPDATED(服务器确认本次会话初始化)后才为真。
    // WS 连上≠会话就绪——握手到服务器确认之间(约几百ms)若上行音频抢先发出, 会被服务器逐帧
    // 回 code:400 拒收, 致冷连接(长挂机后首次唤醒)第一句被丢。上行发送任务以此为门控,
    // 就绪前 opus 帧留在编码队列(cias)里兜着, 就绪即冲刷, 不丢首句。送task读、WS task写, 单字节volatile。
    volatile bool chat_ready;

    uint64_t bin_recv_count;
    uint64_t bin_send_count;
};

struct joyinside *_g_joyinside = NULL;

extern bool multi_dialogue_is_enable();
extern void joyinside_cloud_audio_send_stop();
extern void joyinside_cloud_audio_send_start();
extern bool app_audio_play_mp3(const char *uri);
extern bool app_audio_play_prompt_wav(const char *uri);

extern void set_chat_timer(bool value);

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
#define ET_D_INTERRUPTED         "CALL_AGENT_INTERRUPTED"
#define ET_D_INTERRUPT          "INTERRUPT"
#define ET_D_VOICE_CHAT_EXIT    "VOICE_CHAT_EXIT_EVENT"
#define ET_D_CALL_INTENT_END    "CALL_INTENT_END_EVENT"

typedef void (*process_func)(cJSON *obj);

typedef struct {
    char *name;
    process_func func;
}process_table_t;

#if 0
extern static void d_event_func(cJSON *content);
extern static void d_tts_func(cJSON *content);
extern static void d_asr_func(cJSON *content);
extern static void d_agent_func(cJSON *content);
extern static void d_activity_func(cJSON *content);
extern static void d_pong_func(cJSON *content);

extern static void e_cfg_func(cJSON *obj);
extern static void e_chat_update_func(cJSON *);
extern static void e_agent_start_func(cJSON *);
extern static void e_empty_content_func(cJSON *);
extern static void e_tts_sentence_start_func(cJSON *);
extern static void e_tts_complete_func(cJSON *);
extern static void e_complete_func(cJSON *);
extern static void e_interrupted_func(cJSON *);
extern static void e_chat_exit_func(cJSON *);
extern static void e_call_end_func(cJSON *);
#endif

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
    joyinside_log_debug("uri_params(%d): %s", strlen(uri_params), uri_params);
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

static void set_event(int event)
{
    if ( _g_joyinside->event_cb ) {
        _g_joyinside->event_cb(event, _g_joyinside->user_ptr);
    }
}


/* -----------------event message------ */
static void e_cfg_func(cJSON *eventData_obj)
{
    
}

static void e_chat_update_func(cJSON *eventData_obj)
{
    // 服务器确认本次会话初始化完成 → 会话真正就绪, 现在上行音频才不会被 400 拒收。
    // 置就绪并踢一下发送任务, 把就绪前留在编码队列里的首句一次性冲刷出去(不丢首句)。
    if (_g_joyinside) {
        _g_joyinside->chat_ready = true;
        joyinside_cloud_audio_send_start();
    }
}

static void e_agent_start_func(cJSON *eventData_obj)
{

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
    cJSON *text_obj = cJSON_GetObjectItem(eventData_obj, "text");
    if (!text_obj || !cJSON_IsString(text_obj) || text_obj->valuestring == NULL) {
        joyinside_log_warn("The TTS_SENTENCE_START text is empty.");
        return;
    }
    int text_len = strlen(text_obj->valuestring);

    //joyinside_log_debug("TTS_SENTENCE_START text is(%d): %s\n", strlen(text_obj->valuestring), text_obj->valuestring);
    joyinside_log_debug("TTS_SENTENCE_START text is: %s\n", text_obj->valuestring);

    protocol_write_tts_sentence((uint8_t *)text_obj->valuestring, text_len, NULL);
}

static void e_tts_complete_func(cJSON *eventData_obj)
{   
    set_chat_timer(true);
    joyinside_log_debug("e_tts_complete_func..");
    set_event(JOYINSIDE_CLOUD_TTS_COMPLETE);
}

static void e_complete_func(cJSON *eventData_obj)
{

}

static void e_interrupted_func(cJSON *eventData_obj)
{
    set_event(JOYINSIDE_CLOUD_CHAT_INTERRUPT);
}

static void e_interrupt_func(cJSON *eventData_obj)
{
    /* 云端每轮新应答前会先下发 INTERRUPT，用它收尾上一轮播放会话：
     * 清环形缓冲并复位 play_started，使下一块音频能重新发 NET_PLAY_START。 */
    cias_play_data_reset();
    cias_send_play_data_end();
}

static void e_chat_exit_func(cJSON *eventData_obj)
{
    set_event(JOYINSIDE_CLOUD_CHAT_EXIT);
}

static void e_call_end_func(cJSON *eventData_obj)
{
    //set_event(JOYINSIDE_CLOUD_CHAT_EXIT);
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
    {ET_D_INTERRUPT,            e_interrupt_func},
    {ET_D_VOICE_CHAT_EXIT,      e_chat_exit_func},
    {ET_D_CALL_INTENT_END,      e_call_end_func}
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
    }

    return;
}

extern void protocol_write_asr_text(uint8_t *data, uint16_t len, void *user_data);

// ── 单轮"去唤醒词"内容判据 ──────────────────────────────────────────────────
// 唤醒词由 Kconfig 配置(CONFIG_WAKEUP_WORD), 必须与 US673 KWS 模型实际唤醒词一致(换词需同换 US673 固件)。
// 须为"正常结构的多字汉字词"(非纯单字叠字如"嘟嘟嘟嘟"、非日常常用词、纯汉字), 否则内容匹配会漏判/误判。
#ifdef CONFIG_WAKEUP_WORD
#define WAKEUP_WORD  CONFIG_WAKEUP_WORD
#else
#define WAKEUP_WORD  "你好东东"
#endif

void joyinside_cloud_chat_interrupt(void);   // 前向声明(定义在本文件后)

// UTF-8 首字节 -> 该字符字节数
static int jd_utf8_clen(unsigned char c)
{
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

// ASR 文本(UTF-8)去掉标点/空格/ASCII 后, 是否"仅由唤醒词按序整数次(≥1)重复构成"。
// 只让 CJK 基本区汉字(UTF-8 3字节首字节 0xE4~0xE9)参与匹配; 中文标点(，。首字节 0xE3/0xEF)、
// 空格、ASCII 一律跳过 → 与 ASR 怎么加标点/断句无关。按序精确:
//   "你好东东"/"，你好东东"/"你好，东东"/"你好东东你好东东" → true;
//   "你好东东今天天气" → false(带命令的不误杀)。
static bool asr_is_wakeword_only(const char *text)
{
    const char *w = WAKEUP_WORD;
    int wlen = (int)strlen(w);
    if (!text || wlen == 0) return false;
    int wi = 0, full = 0;   // wi: 唤醒词已匹配字节偏移; full: 已凑满的完整唤醒词次数
    const unsigned char *p = (const unsigned char *)text;
    while (*p) {
        int clen = jd_utf8_clen(*p);
        for (int k = 1; k < clen; k++) if (!p[k]) return false;   // 防 UTF-8 截断
        if (p[0] >= 0xE4 && p[0] <= 0xE9) {                       // 汉字(CJK基本区近似): 必须按序匹配
            if (wi + clen > wlen) return false;
            if (memcmp(p, w + wi, clen) != 0) return false;
            wi += clen;
            if (wi == wlen) { wi = 0; full++; }
        }
        p += clen;                                                // 非汉字(标点/空格/ASCII): 跳过
    }
    return (full >= 1 && wi == 0);   // 至少1次完整, 且无残缺半个唤醒词
}

static void d_asr_func(cJSON *content_obj)
{
    set_chat_timer(true);

    if (!content_obj) {
        joyinside_log_err("ASR not the content obj, drop this message.");
        return;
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
    protocol_write_asr_text((uint8_t *)text_obj->valuestring, strlen(text_obj->valuestring), NULL);

    if (strncmp(textType_obj->valuestring, "IS_FINAL", strlen(textType_obj->valuestring)) == 0) {
        joyinside_log_info("ASR IS_FINAL");
        // 单轮去唤醒词: 二次唤醒打断时 US673 会把"你好东东"也上云, 云端 ASR 成一句用户话触发新一轮回复,
        // 而单轮下该回复不可打断→体验差。若本轮 ASR 文本仅为唤醒词(过滤标点后按序整数次重复), 判为
        // "纯打断、无命令": 补一次打断掐掉云端刚起的这轮, 不进答复/上行抑制流程, 保持监听等用户真命令。
        if (!multi_dialogue_is_enable() && asr_is_wakeword_only(text_obj->valuestring)) {
            joyinside_log_info("单轮: 本轮ASR仅唤醒词, 判为纯打断, 掐本轮不回复");
            joyinside_cloud_chat_interrupt();
            return;
        }
        set_event(JOYINISDE_CLOUD_CHAT_ASR_FINAL);
    }
}

static void d_agent_func(cJSON *content)
{
    cJSON *eventType_obj = cJSON_GetObjectItem(content, "eventType");
    if (!eventType_obj || !cJSON_IsString(eventType_obj) || eventType_obj->valuestring == NULL) {
        joyinside_log_debug("Not find eventType.");
        return;
    }

    if ((strlen("TTS_COMPLETE") == strlen(eventType_obj->valuestring)) &&
        (strncmp( eventType_obj->valuestring, "TTS_COMPLETE", strlen(eventType_obj->valuestring)) == 0)) {
        //Do nothing.
        //printf("TTS_COMPLETE: %s\n", cJSON_PrintUnformatted(eventType_obj));
        set_event(JOYINSIDE_CLOUD_TTS_COMPLETE);
    } else if ( (strlen("CALL_AGENT_INTERRUPTED") == strlen(eventType_obj->valuestring)) &&
        (strncmp( eventType_obj->valuestring, "CALL_AGENT_INTERRUPTED", strlen(eventType_obj->valuestring)) == 0)) {
            //TODO, reset the opus and pcm buffer.
    } else if ((strlen("VOICE_CHAT_EXIT_EVENT") == strlen(eventType_obj->valuestring)) &&
        (strncmp( eventType_obj->valuestring, "VOICE_CHAT_EXIT_EVENT", strlen(eventType_obj->valuestring)) == 0)) {
            joyinside_log_debug("VOICE_CHAT_EXIT_EVENT. need close the ws connect. and exit this tolk");
            joyinside_cloud_disconnect();
    } else if ((strlen("CALL_INTENT_END_EVENT") == strlen(eventType_obj->valuestring)) &&
        (strncmp( eventType_obj->valuestring, "CALL_INTENT_END_EVENT", strlen(eventType_obj->valuestring)) == 0)) {
            joyinside_log_debug("CALL_INTENT_END_EVENT. need close the ws connect. and exit this tolk");
            //joyinside_cloud_disconnect();
    } else if((strlen("TTS_SENTENCE_START") == strlen(eventType_obj->valuestring)) &&
        (strncmp( eventType_obj->valuestring, "TTS_SENTENCE_START", strlen(eventType_obj->valuestring)) == 0)) {

        cJSON *data_obj = cJSON_GetObjectItem(content, "eventData");
        if (!data_obj || !cJSON_IsObject(data_obj)) {
            joyinside_log_err("Not find the eventData object in TTS_SENTENCE_START.");
            return;
        }
        cJSON *text_obj = cJSON_GetObjectItem(data_obj, "text");
        if (!text_obj || !cJSON_IsString(text_obj) || text_obj->valuestring == NULL) {
            joyinside_log_err("The TTS_SENTENCE_START text is empty.");
            return;
        }
        joyinside_log_debug("The TTS_SENTENCE_START text is: %s\n", text_obj->valuestring);

        protocol_write_tts_sentence((uint8_t *)text_obj->valuestring, strlen(text_obj->valuestring), NULL);

    } else if((strlen("INTERRUPT") == strlen(eventType_obj->valuestring)) &&
        (strncmp( eventType_obj->valuestring, "INTERRUPT", strlen(eventType_obj->valuestring)) == 0)) {
            joyinside_log_debug(">>>>>INTERRUPT");
            cias_play_data_reset();
            cias_send_play_data_end();
    } else if((strlen("CALL_AGENT_START_EVENT") == strlen(eventType_obj->valuestring)) &&
        (strncmp( eventType_obj->valuestring, "CALL_AGENT_START_EVENT", strlen(eventType_obj->valuestring)) == 0)) {
    } else {
        joyinside_log_debug(">>Not need process this event.");
        //printf("this event: %s\n", cJSON_PrintUnformatted(content));
    }

    return;
}

static void d_activity_func(cJSON *content)
{

}

static void d_pong_func(cJSON *content)
{
}

// ---- 有声书下行事件(contentType=AUDIO_BOOK) ----
#define ET_B_PLAY   "AUDIO_BOOK_PLAY"
#define ET_B_STOP   "AUDIO_BOOK_STOP"
#define ET_B_PONG   "AUDIO_BOOK_PONG"

// joyinside_book.c 提供: 缓存开播参数(供随后 JOYINSIDE_CLOUD_BOOK_PLAY 事件启动播放)
extern int audio_book_set_params(audio_message_t *msg, const char *id, const char *chapter_id,
                                 const char *audio_url, bool include_tts);

static void b_play_func(cJSON *eventData_obj)
{
    if (!eventData_obj) {
        return;
    }
    // 必选字段: bookId / chapterId / audioURL。其余(bookName/chapterName/totalLength/imageURL/
    // includeTTS)为展示或时序辅助, 缺失不致命(仅告警), 以最大兼容服务端字段变动。
    cJSON *id_obj         = cJSON_GetObjectItem(eventData_obj, "bookId");
    cJSON *chapter_id_obj = cJSON_GetObjectItem(eventData_obj, "chapterId");
    cJSON *audio_url_obj  = cJSON_GetObjectItem(eventData_obj, "audioURL");
    if (!cJSON_IsString(id_obj) || !id_obj->valuestring ||
        !cJSON_IsString(chapter_id_obj) || !chapter_id_obj->valuestring ||
        !cJSON_IsString(audio_url_obj) || !audio_url_obj->valuestring) {
        joyinside_log_err("book play: bookId/chapterId/audioURL missing, drop.");
        return;
    }

    cJSON *name_obj    = cJSON_GetObjectItem(eventData_obj, "bookName");
    cJSON *cname_obj   = cJSON_GetObjectItem(eventData_obj, "chapterName");
    cJSON *tts_obj     = cJSON_GetObjectItem(eventData_obj, "includeTTS");
    bool include_tts   = cJSON_IsBool(tts_obj) ? cJSON_IsTrue(tts_obj) : true;

    joyinside_log_info("book play: %s(%s) chapter=%s(%s) includeTTS=%d url=%s",
            cJSON_IsString(name_obj) ? name_obj->valuestring : "?", id_obj->valuestring,
            cJSON_IsString(cname_obj) ? cname_obj->valuestring : "?", chapter_id_obj->valuestring,
            include_tts, audio_url_obj->valuestring);

    audio_book_set_params(_g_joyinside->msg, id_obj->valuestring, chapter_id_obj->valuestring,
                          audio_url_obj->valuestring, include_tts);
    set_event(JOYINSIDE_CLOUD_BOOK_PLAY);
}

static void b_stop_func(cJSON *eventData_obj)
{
    joyinside_log_info("book stop (from cloud).");
    set_event(JOYINSIDE_CLOUD_BOOK_STOP);
}

static void b_pong_func(cJSON *eventData_obj)
{
    // 心跳应答: 仅确认链路存活, 无需处理。
}

const static process_table_t book_process_table[] = {
    {ET_B_PLAY,     b_play_func},
    {ET_B_STOP,     b_stop_func},
    {ET_B_PONG,     b_pong_func},
};

static void d_book_func(cJSON *content_obj)
{
    if (!content_obj) {
        joyinside_log_err("AUDIO_BOOK message no content obj, drop.");
        return;
    }
    cJSON *type_obj = cJSON_GetObjectItem(content_obj, "eventType");
    if (!type_obj || !cJSON_IsString(type_obj) || type_obj->valuestring == NULL) {
        joyinside_log_debug("AUDIO_BOOK no eventType, drop.");
        return;
    }
    cJSON *event_data = cJSON_GetObjectItem(content_obj, "eventData");
    for (int i = 0; i < sizeof(book_process_table) / sizeof(process_table_t); i++) {
        if ((strlen(book_process_table[i].name) == strlen(type_obj->valuestring)) &&
            (strncmp(type_obj->valuestring, book_process_table[i].name, strlen(book_process_table[i].name)) == 0)) {
                joyinside_log_debug("book event %s process.", book_process_table[i].name);
                book_process_table[i].func(event_data);
        }
    }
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
    // 精简收包日志: 有声书心跳应答(AUDIO_BOOK + AUDIO_BOOK_PONG)每秒一条且无信息量 → 静默跳过;
    // 其余消息只打一行摘要(contentType + eventType), 不再整条 JSON dump。需要看全文时启用下面 verbose 那行。
    {
        cJSON *ct  = cJSON_GetObjectItem(root, "contentType");
        cJSON *cnt = cJSON_GetObjectItem(root, "content");
        const char *ctype = (ct && cJSON_IsString(ct) && ct->valuestring) ? ct->valuestring : "?";
        cJSON *et = cnt ? cJSON_GetObjectItem(cnt, "eventType") : NULL;
        const char *etype = (et && cJSON_IsString(et) && et->valuestring) ? et->valuestring : "";
        if (strcmp(ctype, "AUDIO_BOOK") != 0 || strcmp(etype, "AUDIO_BOOK_PANG") != 0)
            joyinside_log_debug("<CLOUD-RX> %s %s", ctype, etype);
        // 诊断: 每次收到服务端心跳应答(PANG)打印距上次间隔 + 完整报文, >2.5s 加标记 → 服务端停回应。
        if (strcmp(ctype, "AUDIO_BOOK") == 0 && strcmp(etype, "AUDIO_BOOK_PANG") == 0) {
            static int64_t s_last_pang_us = 0;
            int64_t now = esp_timer_get_time();
            int64_t iv_ms = s_last_pang_us ? (now - s_last_pang_us) / 1000 : -1;
            s_last_pang_us = now;
            char *pj = cJSON_PrintUnformatted(root);
            joyinside_log_info("<BPANG> +%lldms%s %s", (long long)iv_ms,
                               (iv_ms > 2500) ? " <<<服务端>2.5s没回应!" : "", pj ? pj : "");
            if (pj) cJSON_free(pj);
        }
        // 需要整条报文时临时启用(注意: 日志缓冲 LOG_BUF_SIZE=256, 长报文会被截断):
        // char *j = cJSON_PrintUnformatted(root); if (j) { joyinside_log_debug("cloud recv: %s", j); cJSON_free(j); }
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
            content_process_table[i].func(content_obj);
            break;
        }
    }

audio_process_end:

    if (root) {
        cJSON_Delete(root);
    }
}

// ───────────────────── 临时诊断埋点(排查WS掉线, 可整体摘除) ─────────────────────
// 埋点3: 堆/WS任务栈HWM快照。周期(10s)由 s_diag_timer 触发, 断连/出错时也打一次。
static esp_timer_handle_t s_diag_timer = NULL;
static void diag_log_stats(const char *why)
{
    UBaseType_t hwm = 0;
    // 本工程 CONFIG_FREERTOS_MAX_TASK_NAME_LEN=8: 任务名存储被截到7字符, 且 xTaskGetHandle 断言
    //   查询名 strlen<8。组件任务 "websocket_task" 实际存为 "websock", 故必须用截断名查询, 否则断言重启。
    TaskHandle_t h = xTaskGetHandle("websock");
    if (h) hwm = uxTaskGetStackHighWaterMark(h);
    // 诊断路2: 全局 TCP 段收发累计 + 距上次tick的增量(Δ)。判读: silent窗口里 xmit Δ 仍>0 =
    //   设备TCP层持续在往外发段(=ping真出去了); recv Δ=0 = 收不到东西(服务端侧);
    //   连 xmit Δ 都=0 = 设备/链路侧没发出去。注意是全局(WS+书HTTP+xcp), 需配合<BOOK-NET>区分。
#if LWIP_STATS
    static u32_t s_tx_prev = 0, s_rx_prev = 0;
    u32_t tx = lwip_stats.tcp.xmit, rx = lwip_stats.tcp.recv;
    u32_t dtx = tx - s_tx_prev, drx = rx - s_rx_prev;
    s_tx_prev = tx; s_rx_prev = rx;
    joyinside_log_info("<DIAG> %s | heap int free=%u min=%u | psram free=%u | ws_task stack_hwm=%u | tcp xmit=%u(Δ%u) recv=%u(Δ%u)",
        why,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
        (unsigned)hwm,
        (unsigned)tx, (unsigned)dtx, (unsigned)rx, (unsigned)drx);
#else
    joyinside_log_info("<DIAG> %s | heap int free=%u min=%u | psram free=%u | ws_task stack_hwm=%u",
        why,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
        (unsigned)hwm);
#endif
}
static void diag_stats_timer_cb(void *arg) { (void)arg; diag_log_stats("tick"); }
static void diag_stats_start(void)
{
    if (s_diag_timer) return;
    esp_timer_create_args_t a = { .callback = diag_stats_timer_cb, .name = "diag_stats" };
    if (esp_timer_create(&a, &s_diag_timer) == ESP_OK) {
        esp_timer_start_periodic(s_diag_timer, (uint64_t)10 * 1000 * 1000);   // 10s
    }
}
// 埋点1: 记录收到 WS PONG 的时刻与距上次的间隔(组件对每个收到帧都派发DATA事件, 含PONG)。
static int64_t s_last_pong_us = 0;
// ───────────────────────────────────────────────────────────────────────────────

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
        set_chat_timer(true);
        // 二进制是流式音频, 逐片(data_len, 受buffer_size约束)转发即可, 不缓冲整帧;
        // 故不应按payload_len(整帧总长)卡限制, 否则大音频帧会被成批丢弃导致播放卡顿
        // mp3数据是大块下发, 需要按PLAY_DATA_MAX_LEN切片
        {
            const uint8_t *p = (const uint8_t *)data->data_ptr;
            int remaining = data->data_len;
            while (remaining > 0) {
                int chunk = remaining > PLAY_DATA_MAX_LEN ? PLAY_DATA_MAX_LEN : remaining;
                cias_send_play_data(p, chunk);
                p += chunk;
                remaining -= chunk;
            }
        }
        _g_joyinside->bin_recv_count += data->data_len;
        break;        
    case WS_TRANSPORT_OPCODES_PING: //0x09: //ping
        joyinside_log_info("Recv the ping frame.");
        break;
    case WS_TRANSPORT_OPCODES_PONG: //0x0A: //pong
        {
            int64_t now = esp_timer_get_time();
            int64_t delta_ms = s_last_pong_us ? (now - s_last_pong_us) / 1000 : -1;
            s_last_pong_us = now;
            joyinside_log_info("<WSPP> PONG recv, +%lldms", (long long)delta_ms);
        }
        break;
    case 0x08://close
        joyinside_log_info("Recv the joyinside close frame.");
        break;
    default:

        break;
    }
}

extern void joyinside_cloud_audio_send_start();
extern void joyinside_cloud_audio_send_stop();

static void joyinside_event_handler(void *handler_args, esp_event_base_t event_base,
                                  int32_t event_id, void *event_data)
{
    esp_websocket_event_data_t *data = (esp_websocket_event_data_t *)event_data;
    
    switch (event_id) {
        case WEBSOCKET_EVENT_CONNECTED:
            joyinside_log_info("WebSocket已连接");
            set_event(JOYINSIDE_CLOUD_CLIENT_EVENT_CONNECTED);
            break;
         case WEBSOCKET_EVENT_DATA: {
            // 诊断L3: 给 client task 处理单个下行帧计时。esp_websocket_client 是单任务模型——
            // 发 WS PING(15s)、读下行、跑本函数都在同一 task。若这里(尤其 0x02 音频经 cias_send_play_data
            // 遇 UART/播放环背压)阻塞几秒, 该 task 就既发不出 PING 也读不到 PONG, 表现成"设备侧 WS 故障"。
            int64_t _rx0 = esp_timer_get_time();
            int _op = data->op_code, _dl = data->data_len;
            joyinside_ws_data_process(data);
            int64_t _rx_ms = (esp_timer_get_time() - _rx0) / 1000;
            if (_rx_ms > 200)
                joyinside_log_warn("<WSRX> op=0x%02x %dB 占用 client task %lldms(期间发不出PING/收不到PONG)",
                                   _op, _dl, (long long)_rx_ms);
            break;
         }

            
        case WEBSOCKET_EVENT_ERROR:
            joyinside_log_err("WebSocket erroe event");
            joyinside_log_err("SSL err: %d", data->error_handle.esp_tls_last_esp_err);
            joyinside_log_err("SSL mbedtls err:%d", data->error_handle.esp_tls_stack_err);
            joyinside_log_err("SSL mbedtls flags: 0x%x", data->error_handle.esp_tls_cert_verify_flags);
            // 诊断: AI WS 出错瞬间内部堆水位/最大连续块, 判断掉线是否与内部堆紧张/碎片相关。
            joyinside_log_err("<HEAP> at WS error: int free=%u min=%u largest=%u",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));

            _g_joyinside->chat_ready = false;   // 连接出错, 会话失效, 须重新等 SERVER_VOICE_CHAT_UPDATED
            set_event(JOYINSIDE_CLOUD_CLIENT_EVENT_ERROR);
            break;

        case WEBSOCKET_EVENT_DISCONNECTED:
            joyinside_log_info("WebSocket disconnect");
        case WEBSOCKET_EVENT_CLOSED:
            joyinside_log_info("WebSocket cloesed.");
        case WEBSOCKET_EVENT_FINISH:
            joyinside_log_info("WebSocket client finished.");
            _g_joyinside->chat_ready = false;   // 连接断开, 会话失效, 下次须重新等 SERVER_VOICE_CHAT_UPDATED
            joyinside_cloud_audio_send_stop();
            set_event(JOYINSIDE_CLOUD_CLIENT_EVENT_DISCONNECTED);
            break;
        default:
            break;
    }
}

int joyinside_cloud_connect()
{
    if (!_g_joyinside || !_g_joyinside->client) {
        return JOYINSIDE_ERR_NOT_INIT;
    }

    if ( joyinside_cloud_is_conneced() ) {
        return JOYINSIDE_ERR_BUSY;
    }

    if (esp_websocket_client_is_connected(_g_joyinside->client)) {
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
    
    if (esp_websocket_client_set_uri(_g_joyinside->client, uri ) != ESP_OK) {
        free(uri);
        return JOYINSIDE_ERR_INVALID_ARG;
    }

    // 启动WebSocket客户端
    _g_joyinside->chat_ready = false;   // 新连接: 会话未就绪, 待收到 SERVER_VOICE_CHAT_UPDATED 才放行上行
    esp_err_t start_ret = esp_websocket_client_start(_g_joyinside->client);
    if (start_ret != ESP_OK) {
        free(uri);
        return JOYINSIDE_ERR_FAIL;
    }

    free(uri);

    joyinside_log_info("WebSocket客户端初始化成功");

    set_event(JOYINSIDE_CLOUD_CLIENT_EVENT_CONNETTINT);

    return JOYINSIDE_ERR_OK;
}

int joyinside_cloud_disconnect()
{   
    if ( !_g_joyinside || !_g_joyinside->client ) {
        return JOYINSIDE_ERR_FAIL;
    }
    joyinside_cloud_audio_send_stop();
    //opus_encodec_queue_reset();
    esp_websocket_client_close(_g_joyinside->client, pdMS_TO_TICKS(5));
    return JOYINSIDE_ERR_OK;
}

int joyinside_cloud_is_conneced()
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

    free(_g_joyinside);
    _g_joyinside = NULL;

}

int joyinside_ws_write_text(unsigned char *text, int len)
{
    int r = 0, s = 0;
    int64_t _t0 = esp_timer_get_time();   // 诊断埋点2: WS发送耗时(抓TCP发送窗口被填满的背压)
    while (s < len) {
        r = esp_websocket_client_send_text(_g_joyinside->client, (const char *)text+s, len-s, pdMS_TO_TICKS(6000));
        if (r <= 0) {
            break;
        }
        s += r;
    }
    {
        int64_t _ms = (esp_timer_get_time() - _t0) / 1000;
        if (_ms > 500 || s != len)
            joyinside_log_warn("<WSTX> text %dB took %lldms sent=%d task=%s", len, (long long)_ms, s, pcTaskGetName(NULL));
    }
    if ( s == len ) {
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
}

int joyinside_ws_write_bin(unsigned char *bin, int len)
{
    int r = 0, s = 0;
    int64_t _t0 = esp_timer_get_time();   // 诊断埋点2
    while (s < len) {
        r = esp_websocket_client_send_bin(_g_joyinside->client, (const char *)bin+s, len-s, pdMS_TO_TICKS(6000));
        if (r <= 0) {
            break;
        }
        s += r;
    }
    {
        int64_t _ms = (esp_timer_get_time() - _t0) / 1000;
        if (_ms > 500 || s != len)
            joyinside_log_warn("<WSTX> bin %dB took %lldms sent=%d task=%s", len, (long long)_ms, s, pcTaskGetName(NULL));
    }
    if ( s == len ) {
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
}

#define OPUS_FRAME_MS 60
#define AUDIO_S_RATE 16000
#define AUDIO_S_CHANNEL 1
#define AUDIO_S_BIT 16
#define AUDIO_S_FRAME_SIZE (AUDIO_S_RATE * OPUS_FRAME_MS / 1000 * 2)

#define OPUS_BUFF_SIZE (512)

void joyinside_cloud_audio_send_start()
{
    if(_g_joyinside && _g_joyinside->event) {
        xEventGroupSetBits(_g_joyinside->event, AUDIO_SEND_EVENT_ID);
    }
}

void joyinside_cloud_audio_send_stop()
{
    if (_g_joyinside && _g_joyinside->event) {
        xEventGroupClearBits(_g_joyinside->event, AUDIO_SEND_EVENT_ID);
    }
}

#define OPUS_FRAM_MAX (512)
extern QueueHandle_t opus_get_encodec_queue();

static void joyinside_cloud_send_task(void *arg)
{
    unsigned char* opus = (unsigned char *)heap_caps_malloc(OPUS_FRAM_MAX, MALLOC_CAP_SPIRAM);
    if (!opus) {
        joyinside_log_err("OOM at alloc opus buff.");
        goto joyinside_cloud_send_task_end;
    }

    int err = 0;
    int olen = 0;
    while (_g_joyinside->running ) {

        xEventGroupWaitBits(_g_joyinside->event, 
                AUDIO_SEND_EVENT_ID, pdFALSE, pdFALSE, portMAX_DELAY);

        if (!_g_joyinside->running) {
            break;
        }
        if (!joyinside_cloud_is_conneced() || !_g_joyinside->chat_ready) {
            // WS未连 或 会话尚未就绪(未收到SERVER_VOICE_CHAT_UPDATED): 先不发, 让opus帧留在
            // 编码队列里兜着(cias侧持续入队), 待就绪时由 e_chat_update_func 踢任务一次性冲刷。
            // 否则就绪前发出去的帧会被服务器逐帧400拒收, 冷连接首句被丢。
            xEventGroupClearBits(_g_joyinside->event, AUDIO_SEND_EVENT_ID);
            continue;
        }

        olen = cias_recv_encode_data(opus, OPUS_FRAM_MAX, 100);
        if (olen > 0) {
            if (joyinside_ws_write_bin(opus, olen) == JOYINSIDE_OK) {
            } else {
                if ( !joyinside_cloud_is_conneced() ) {
                    xEventGroupClearBits(_g_joyinside->event, AUDIO_SEND_EVENT_ID);
                }
                joyinside_log_warn("ws bin send failed. drop the opus data.");
            }
        }
    }

joyinside_cloud_send_task_end:
    if (opus) {
        heap_caps_free(opus);
        opus = NULL;
    }

    joyinside_log_info("ws audio send task stop.");
    vTaskDelete(NULL);
}


void joyinside_cloud_chat_interrupt()
{
    if (joyinside_cloud_is_conneced()) {
        audio_interrupt_send(NULL, _g_joyinside->msg);
    }
}

void joyinside_cloud_text_input(char *text)
{
}


int joyinside_cloud_text_to_speech(char *text)
{
    if (! joyinside_cloud_is_conneced()) {
        return -1;
    }    
    joyinside_cloud_chat_interrupt();
    app_audio_play_reset();
    //audio_message_reset(_g_joyinside->msg);

    if (audio_text_to_speech(_g_joyinside->msg, text) == 0) {
        return 0;
    } 
    return -1;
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

    _g_joyinside->event_cb = statuscb;
    _g_joyinside->user_ptr = user_ptr;

    esp_websocket_client_config_t ws_cfg = {
        .task_prio = 5,
        .task_stack = 6*1024,
        .buffer_size = 16384,
        .ping_interval_sec = 15,          // 每15s发一个WS PING(60/15=4次判死窗口内的机会)
        .pingpong_timeout_sec = 60,       // 连续60s收不到PONG判掉线重连。放宽到60s(原45s): 实测服务端偶发
                                          //   数十秒静默(多为30~60s), 60s 可容忍大部分而不误杀; 超60s基本是真异常, 断开重连合理。
        .disable_pingpong_discon = false, // 保留"无PONG判死"安全网(no-PONG 大概率服务端问题, 但仍留兜底防真死连接)
        .disable_auto_reconnect = true,   // 自动重连由 main.c schedule_reconnect 有界+退避管理, 不用内建重连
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

    // 诊断埋点3: 启动 10s 周期的 堆/WS任务栈HWM 打点(只创建一次)。
    diag_stats_start();
    // 诊断L2: 露出 esp_websocket_client 自带的 WS 协议层 ping/pong 日志——
    //   "Sending PING..."(每 ping_interval 发出的 0x09, 看设备是否按时发心跳)、
    //   "Sending PONG..."(回服务端 ping)、"no PONG received..."(判死)、"Received close frame"。
    //   需 sdkconfig CONFIG_LOG_MAXIMUM_LEVEL>=4(DEBUG) 才能编译出这些 ESP_LOGD; 只对本 tag 开, 不刷屏。
    esp_log_level_set("websocket_client", ESP_LOG_DEBUG);
    _g_joyinside->text_data = heap_caps_malloc(WS_FRAME_MAX, MALLOC_CAP_SPIRAM);
    if (!_g_joyinside->text_data) {
        joyinside_cloud_deinit();
        joyinside_log_err("OOM at alloc text buffer");
        joyinside_cloud_deinit();
        return JOYINSIDE_ERR_FAIL;

    }

    if (!_g_joyinside->msg) {
        _g_joyinside->msg = audio_message_create(global_get_did());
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

    _g_joyinside->event = xEventGroupCreate();
    if (!_g_joyinside->event) {
        joyinside_log_err("xEventGroupCreate player event failed.");
        joyinside_cloud_deinit();
        return JOYINSIDE_ERR_FAIL;
    }
    //xEventGroupSetBits(_g_joyinside->event, AUDIO_SEND_EVENT_ID);


#define AI_SEND_TASK_STACK (8*1024)
    _g_joyinside->running = 1;
    int ret = xTaskCreatePinnedToCoreWithCaps(joyinside_cloud_send_task, "audio_s", 
            AI_SEND_TASK_STACK, NULL, 9, &_g_joyinside->send_task_hander, tskNO_AFFINITY, MALLOC_CAP_SPIRAM);
    if ( ret != pdPASS || !_g_joyinside->send_task_hander ) {
        joyinside_log_err("xTaskCreateStaticPinnedToCore send stask error.");
        joyinside_cloud_deinit();
        return JOYINSIDE_ERR_FAIL;
    }

    set_event(JOYINSIDE_CLOUD_CLIENT_EVENT_INIT);
    return JOYINSIDE_ERR_OK;
}

// 有声书心跳: 供 joyinside_book.c 的 ping 定时器调用, 用当前会话的 mid 上行 AUDIO_BOOK_PING。
int joyinside_book_ping(void)
{
    if (_g_joyinside && _g_joyinside->msg)
        return audio_message_book_ping(_g_joyinside->msg);
    return -1;
}

