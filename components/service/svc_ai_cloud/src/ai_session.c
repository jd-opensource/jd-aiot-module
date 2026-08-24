/*
 * AI dialog session state machine: WS frame accumulation + spliced JSON parse,
 * contentType dispatch, EVENT handlers, BINARY -> player feed. All runs on the
 * single esp_websocket_client task, so no locking.
 */

#include "ai_session.h"

#include <string.h>

#include "sdkconfig.h"       /* CONFIG_WAKEUP_WORD */

#include "joyinside_log.h"

#include "cJSON.h"

#include "app_mem.h"
#include "ai_chat_timer.h"   /* ai_chat_timer_tick() */
#include "ai_outbound.h"     /* CLIENT_INTERRUPT (wake-word dedup) */
#include "ai_dialogue.h"     /* subtitle forward + session-end funnel */
#include "drv_us673.h"       /* play channel + DRV_US673_FEED_MAX_LEN */
#include "ai_book.h"         /* AUDIO_BOOK down-link routing + resume */
#include "joyinside_json_dump.h" /* complete RX frame dump */

static const char *TAG = "ai_session";

/* Max accumulated WS text stream; oversized/garbled frames are dropped. */
#define WS_FRAME_MAX (24 * 1024 + 512)

/* Wake word for single-turn dedup. MUST match the US673 KWS model.
   Single source of truth: CONFIG_WAKEUP_WORD in Kconfig.projbuild. */
#define AI_WAKEUP_WORD  CONFIG_WAKEUP_WORD

/* contentType tags (top-level "contentType") */
#define T_EVENT     "EVENT"
#define T_TTS       "TTS"
#define T_ASR       "ASR"
#define T_AGENT     "AGENT"
#define T_ACTIVITY  "ACTIVITY"
#define T_PONG      "PONG"
#define T_BOOK      "AUDIO_BOOK"

/* EVENT eventType tags (content.eventType under contentType=EVENT) */
#define ET_D_CFG_BOT            "CFG_BOT_EVENT"
#define ET_D_CHAT_UPDATED       "SERVER_VOICE_CHAT_UPDATED"
#define ET_D_AGENT_START        "CALL_AGENT_START_EVENT"
#define ET_D_EMPTY_CONTENT      "EMPTY_CONTENT"
#define ET_D_TTS_SENTENCE_START "TTS_SENTENCE_START"
#define ET_D_TTS_COMPLETE       "TTS_COMPLETE"
#define ET_D_COMPLETE           "COMPLETE"
#define ET_D_INTERRUPTED        "CALL_AGENT_INTERRUPTED"
#define ET_D_INTERRUPT          "INTERRUPT"
#define ET_D_VOICE_CHAT_EXIT    "VOICE_CHAT_EXIT_EVENT"
#define ET_D_CALL_INTENT_END    "CALL_INTENT_END_EVENT"

typedef struct {
    const char *name;
    void (*func)(cJSON *obj);
} process_table_t;

/* WS-task-private accumulation buffer (single-writer, unlocked — see header). */
static char *s_text_data;
static int   s_text_data_len;

/* Chat-ready gate: set on SERVER_VOICE_CHAT_UPDATED; read by the uplink task,
   written only on the WS task. */
static volatile bool s_chat_ready;

/* Cloud-exit gate: set on VOICE_CHAT_EXIT, cleared on the next SERVER_VOICE_CHAT_UPDATED.
   While set, the WS down-link drops trailing cloud TTS/events. WS-task only, no lock. */
static volatile bool s_chat_exited;

bool ai_session_is_chat_ready(void)
{
    return s_chat_ready;
}

void ai_session_clear_ready(void)
{
    s_chat_ready = false;
}

void ai_session_set_chat_exited(bool exited)
{
    s_chat_exited = exited;
}

/* UTF-8 lead byte -> character byte count. */
static int utf8_clen(unsigned char c)
{
    if (c < 0x80) {
        return 1;
    }
    if ((c & 0xE0) == 0xC0) {
        return 2;
    }
    if ((c & 0xF0) == 0xE0) {
        return 3;
    }
    if ((c & 0xF8) == 0xF0) {
        return 4;
    }
    return 1;
}

/* True if the text is only the wake word repeated >=1 time. Only CJK basic-block
   Han (lead 0xE4..0xE9) participates; everything else is skipped. */
static bool asr_is_wakeword_only(const char *text)
{
    const char *w = AI_WAKEUP_WORD;
    int wlen = (int)strlen(w);
    if (!text || wlen == 0) {
        return false;
    }
    int wi = 0;
    int full = 0;
    const unsigned char *p = (const unsigned char *)text;
    while (*p) {
        int clen = utf8_clen(*p);
        for (int k = 1; k < clen; k++) {
            if (!p[k]) {
                return false;   /* truncated UTF-8 */
            }
        }
        if (p[0] >= 0xE4 && p[0] <= 0xE9) {
            if (wi + clen > wlen) {
                return false;
            }
            if (memcmp(p, w + wi, clen) != 0) {
                return false;
            }
            wi += clen;
            if (wi == wlen) {
                wi = 0;
                full++;
            }
        }
        p += clen;
    }
    return (full >= 1 && wi == 0);
}

/* ── EVENT handlers (content.eventType under contentType=EVENT) ───────────── */

static void e_cfg_func(cJSON *eventData_obj)
{
    (void)eventData_obj;
}

static void e_chat_update_func(cJSON *eventData_obj)
{
    (void)eventData_obj;
    /* Open the ready gate and mark the dialog active so the driver stops
       discarding uplink PCM (pre-ready utterance flushes once the gate opens). */
    s_chat_ready = true;
    s_chat_exited = false;   /* new round opens the down-link gate (was closed by a prior VOICE_CHAT_EXIT) */
    drv_us673_set_chat_active(true);
    joyinside_log_info(TAG, "chat_ready opened (SERVER_VOICE_CHAT_UPDATED)");
}

static void e_agent_start_func(cJSON *eventData_obj)
{
    (void)eventData_obj;
}

static void e_empty_content_func(cJSON *eventData_obj)
{
    (void)eventData_obj;
}

static void e_tts_sentence_start_func(cJSON *eventData_obj)
{
    if (s_chat_exited) {
        return;   /* turn already ended (VOICE_CHAT_EXIT): drop the farewell subtitle */
    }
    if (!eventData_obj) {
        joyinside_log_err(TAG, "TTS_SENTENCE_START without eventData, drop.");
        return;
    }
    cJSON *text_obj = cJSON_GetObjectItem(eventData_obj, "text");
    if (!text_obj || !cJSON_IsString(text_obj) || text_obj->valuestring == NULL) {
        joyinside_log_warn(TAG, "TTS_SENTENCE_START text empty.");
        return;
    }
    joyinside_log_info(TAG, "TTS: %s", text_obj->valuestring);
    /* Forward the subtitle to the module screen (gated by TTS_ENABLE). */
    ai_dialogue_forward_tts(text_obj->valuestring, (int)strlen(text_obj->valuestring));
}

static void e_tts_complete_func(cJSON *eventData_obj)
{
    (void)eventData_obj;
    if (s_chat_exited) {
        return;   /* turn already ended: don't reply_all_sent, don't re-arm the silence timer */
    }
    if (ai_book_body_is_streaming()) {
        joyinside_log_info(TAG, "TTS_COMPLETE: book body owns player, ignore stale reply completion");
        ai_chat_timer_tick();
        return;
    }
    joyinside_log_info(TAG, "TTS_COMPLETE: reply fully queued, let US673 drain");
    /* Reply fully queued: let US673 drain (never play_end here); refresh the
       silence window on real activity. */
    drv_us673_reply_all_sent();
    ai_chat_timer_tick();
}

static void e_complete_func(cJSON *eventData_obj)
{
    (void)eventData_obj;
    if (s_chat_exited) {
        return;   /* turn already ended: skip book resume / round-end processing */
    }
    joyinside_log_info(TAG, "COMPLETE: dialog round finished");
    /* Dialog round finished: resume a wake-interrupted book from the breakpoint.
       Same WS-task context as ai_book set_params/play, so no extra lock. */
    ai_book_resume();
}

static void e_interrupted_func(cJSON *eventData_obj)
{
    (void)eventData_obj;
    /* CALL_AGENT_INTERRUPTED (round-level barge-in): leave chat_ready open — it
       is connection-scoped, not round-scoped; clearing it would drop the next
       utterance at the uplink gate. */
    joyinside_log_info(TAG, "CALL_AGENT_INTERRUPTED (round-level; chat_ready left open)");
}

static void e_interrupt_func(cJSON *eventData_obj)
{
    (void)eventData_obj;
    if (s_chat_exited) {
        return;   /* turn already ended: no previous round playback to tear down */
    }
    /* INTERRUPT before a new reply: tear down the previous round's playback. */
    joyinside_log_info(TAG, "INTERRUPT: reset previous round playback");
    drv_us673_play_reset();
    drv_us673_play_end();
}

static void e_chat_exit_func(cJSON *eventData_obj)
{
    (void)eventData_obj;
    /* VOICE_CHAT_EXIT: close the down-link gate, tear down via the shared funnel
       (send_interrupt=false — on the WS task, avoid a re-entrant WS send), then
       queue the local exit prompt. All steps non-blocking. */
    s_chat_exited = true;
    ai_dialogue_end_session(false);
    if (ai_book_has_resume_pending()) {
        /* Cloud exited without a new book command: resume the interrupted book
           from its breakpoint (end_session kept the resume context). */
        ai_book_resume();
    } else {
        drv_us673_play_prompt("voice_exit.mp3");
    }
    joyinside_log_info(TAG, "VOICE_CHAT_EXIT: session torn down");
}

static void e_call_end_func(cJSON *eventData_obj)
{
    (void)eventData_obj;
    /* CALL_INTENT_END_EVENT: no-op. */
}

static const process_table_t event_process_table[] = {
    {ET_D_CFG_BOT,            e_cfg_func},
    {ET_D_CHAT_UPDATED,       e_chat_update_func},
    {ET_D_AGENT_START,        e_agent_start_func},
    {ET_D_EMPTY_CONTENT,      e_empty_content_func},
    {ET_D_TTS_SENTENCE_START, e_tts_sentence_start_func},
    {ET_D_TTS_COMPLETE,       e_tts_complete_func},
    {ET_D_COMPLETE,           e_complete_func},
    {ET_D_INTERRUPTED,        e_interrupted_func},
    {ET_D_INTERRUPT,          e_interrupt_func},
    {ET_D_VOICE_CHAT_EXIT,    e_chat_exit_func},
    {ET_D_CALL_INTENT_END,    e_call_end_func},
};

/* ── contentType handlers ────────────────────────────────────────────────── */

static void d_event_func(cJSON *content_obj)
{
    if (!content_obj) {
        joyinside_log_err(TAG, "EVENT without content obj, drop.");
        return;
    }
    cJSON *type_obj = cJSON_GetObjectItem(content_obj, "eventType");
    if (!type_obj || !cJSON_IsString(type_obj) || type_obj->valuestring == NULL) {
        joyinside_log_debug(TAG, "EVENT without eventType, drop.");
        return;
    }
    cJSON *event_data = cJSON_GetObjectItem(content_obj, "eventData");
    /* The full frame (roundId included) is dumped just above, so the per-event
       line stays a compact event marker without re-printing the roundId. */
    for (int i = 0; i < sizeof(event_process_table) / sizeof(process_table_t); i++) {
        if (strcmp(type_obj->valuestring, event_process_table[i].name) == 0) {
            joyinside_log_info(TAG, "event %s", event_process_table[i].name);
            event_process_table[i].func(event_data);
        }
    }
}

static void d_tts_func(cJSON *audio_obj)
{
    /* Inline base64 TTS path unused — streaming TTS arrives as BINARY. Log only. */
    if (!audio_obj) {
        joyinside_log_err(TAG, "TTS without content obj, drop.");
        return;
    }
    cJSON *audioBase64 = cJSON_GetObjectItem(audio_obj, "audioBase64");
    if (!audioBase64 || !cJSON_IsString(audioBase64) || audioBase64->valuestring == NULL) {
        joyinside_log_debug(TAG, "TTS without audioBase64.");
        return;
    }
    joyinside_log_debug(TAG, "TTS audioBase64 len=%d (inline path unused).", (int)strlen(audioBase64->valuestring));
}

static void d_asr_func(cJSON *content_obj)
{
    if (s_chat_exited) {
        return;   /* turn already ended: don't refresh the silence window on stale ASR */
    }
    /* Real activity: refresh the silence window. */
    ai_chat_timer_tick();

    if (!content_obj) {
        joyinside_log_err(TAG, "ASR without content obj, drop.");
        return;
    }
    cJSON *textType_obj = cJSON_GetObjectItem(content_obj, "textType");
    if (!textType_obj || !cJSON_IsString(textType_obj) || !textType_obj->valuestring) {
        joyinside_log_err(TAG, "ASR without textType.");
        return;
    }
    cJSON *text_obj = cJSON_GetObjectItem(content_obj, "text");
    if (!text_obj || !cJSON_IsString(text_obj) || !text_obj->valuestring || strlen(text_obj->valuestring) == 0) {
        joyinside_log_warn(TAG, "ASR text empty.");
        return;
    }
    /* roundId is in the dumped frame above; keep the ASR line to text only. */
    joyinside_log_info(TAG, "ASR(%d): %s", (int)strlen(text_obj->valuestring), text_obj->valuestring);

    /* Forward the recognised text to the module screen (gated by TTS_ENABLE). */
    ai_dialogue_forward_asr(text_obj->valuestring, (int)strlen(text_obj->valuestring));

    /* IS_FINAL: utterance done. Single-turn wake-word-only speech is a pure
       barge-in (send CLIENT_INTERRUPT, no reply). Real commands fall through to
       uplink_block_begin, which blocks uplink until the reply finishes. */
    if (strncmp(textType_obj->valuestring, "IS_FINAL", strlen(textType_obj->valuestring)) == 0) {
        joyinside_log_debug(TAG, "ASR IS_FINAL");
        if (!drv_us673_is_multi_dialogue() && asr_is_wakeword_only(text_obj->valuestring)) {
            joyinside_log_info(TAG, "single-turn: ASR is wake-word only, pure barge-in, no reply");
            ai_outbound_send_interrupt();
            return;
        }
        /* Chirp the ASR-received prompt (s.mp3) on a final utterance; suppressed
           for the wake-word-only barge-in above. */
        drv_us673_play_prompt("s.mp3");
        if (!drv_us673_is_multi_dialogue()) {
            drv_us673_uplink_block_begin();
        }
    }
}

static void d_agent_func(cJSON *content)
{
    /* AGENT wrapper: recognise actionable eventTypes, ignore the rest. */
    if (!content) {
        return;
    }
    cJSON *eventType_obj = cJSON_GetObjectItem(content, "eventType");
    if (!eventType_obj || !cJSON_IsString(eventType_obj) || eventType_obj->valuestring == NULL) {
        joyinside_log_debug(TAG, "AGENT without eventType.");
        return;
    }
    joyinside_log_debug(TAG, "AGENT event: %s", eventType_obj->valuestring);
}

static void d_activity_func(cJSON *content)
{
    (void)content;
}

static void d_pong_func(cJSON *content)
{
    (void)content;
}

/* ── AUDIO_BOOK sub-event handlers (content.eventType under contentType=AUDIO_BOOK) ── */

#define ET_B_PLAY   "AUDIO_BOOK_PLAY"
#define ET_B_STOP   "AUDIO_BOOK_STOP"
#define ET_B_PANG   "AUDIO_BOOK_PANG"   /* server keepalive ack (not PONG) */

static void b_play_func(cJSON *eventData_obj)
{
    if (!eventData_obj) {
        joyinside_log_err(TAG, "book play without eventData, drop.");
        return;
    }
    /* Required: bookId / chapterId / audioURL. Missing any -> drop. */
    cJSON *id_obj         = cJSON_GetObjectItem(eventData_obj, "bookId");
    cJSON *chapter_id_obj = cJSON_GetObjectItem(eventData_obj, "chapterId");
    cJSON *audio_url_obj  = cJSON_GetObjectItem(eventData_obj, "audioURL");
    if (!cJSON_IsString(id_obj) || !id_obj->valuestring ||
        !cJSON_IsString(chapter_id_obj) || !chapter_id_obj->valuestring ||
        !cJSON_IsString(audio_url_obj) || !audio_url_obj->valuestring) {
        joyinside_log_err(TAG, "book play: bookId/chapterId/audioURL missing, drop.");
        return;
    }
    cJSON *tts_obj = cJSON_GetObjectItem(eventData_obj, "includeTTS");
    bool include_tts = cJSON_IsBool(tts_obj) ? cJSON_IsTrue(tts_obj) : true;
    cJSON *duration_obj = cJSON_GetObjectItem(eventData_obj, "totalLength");
    int duration_s = cJSON_IsNumber(duration_obj) && duration_obj->valueint > 0
                   ? duration_obj->valueint : 0;

    cJSON *name_obj  = cJSON_GetObjectItem(eventData_obj, "bookName");
    cJSON *cname_obj = cJSON_GetObjectItem(eventData_obj, "chapterName");
    joyinside_log_info(TAG, "book play: %s(%s) chapter=%s(%s) includeTTS=%d duration=%ds",
             cJSON_IsString(name_obj) ? name_obj->valuestring : "?", id_obj->valuestring,
             cJSON_IsString(cname_obj) ? cname_obj->valuestring : "?", chapter_id_obj->valuestring,
             include_tts, duration_s);

    ai_book_start(id_obj->valuestring, chapter_id_obj->valuestring,
                  audio_url_obj->valuestring, include_tts, duration_s);
}

static void b_stop_func(cJSON *eventData_obj)
{
    (void)eventData_obj;
    joyinside_log_info(TAG, "book stop (from cloud).");
    ai_book_stop();
}

static void b_pang_func(cJSON *eventData_obj)
{
    (void)eventData_obj;
    /* Keepalive ack: link alive, nothing to do. */
}

static const process_table_t book_process_table[] = {
    {ET_B_PLAY, b_play_func},
    {ET_B_STOP, b_stop_func},
    {ET_B_PANG, b_pang_func},
};

static void d_book_func(cJSON *content_obj)
{
    /* Dispatch AUDIO_BOOK sub-events to ai_book. Runs on the WS task, as ai_book expects. */
    if (!content_obj) {
        joyinside_log_err(TAG, "AUDIO_BOOK without content obj, drop.");
        return;
    }
    cJSON *type_obj = cJSON_GetObjectItem(content_obj, "eventType");
    if (!type_obj || !cJSON_IsString(type_obj) || type_obj->valuestring == NULL) {
        joyinside_log_debug(TAG, "AUDIO_BOOK without eventType, drop.");
        return;
    }
    /* PANG fires per-second; log only real state changes (PLAY/STOP). */
    if (strcmp(type_obj->valuestring, "AUDIO_BOOK_PANG") != 0) {
        joyinside_log_info(TAG, "AUDIO_BOOK recv: eventType=%s", type_obj->valuestring);
    }
    cJSON *event_data = cJSON_GetObjectItem(content_obj, "eventData");
    for (int i = 0; i < sizeof(book_process_table) / sizeof(process_table_t); i++) {
        if (strcmp(type_obj->valuestring, book_process_table[i].name) == 0) {
            book_process_table[i].func(event_data);
            break;
        }
    }
}

static const process_table_t content_process_table[] = {
    {T_EVENT,    d_event_func},
    {T_TTS,      d_tts_func},
    {T_ASR,      d_asr_func},
    {T_AGENT,    d_agent_func},
    {T_ACTIVITY, d_activity_func},
    {T_PONG,     d_pong_func},
    {T_BOOK,     d_book_func},
};

static void cloud_recv_process(cJSON *root)
{
    cJSON *code = cJSON_GetObjectItem(root, "code");
    if (!code || !cJSON_IsNumber(code)) {
        joyinside_log_debug(TAG, "no code field.");
        goto process_end;
    }
    if (code->valueint != 200) {
        joyinside_log_debug(TAG, "code != 200: %d", code->valueint);
        goto process_end;
    }
    cJSON *content_type_obj = cJSON_GetObjectItem(root, "contentType");
    if (!content_type_obj || !cJSON_IsString(content_type_obj) || content_type_obj->valuestring == NULL) {
        joyinside_log_err(TAG, "no contentType, drop.");
        goto process_end;
    }
    cJSON *content_obj = cJSON_GetObjectItem(root, "content");
    for (int i = 0; i < sizeof(content_process_table) / sizeof(process_table_t); i++) {
        if (strcmp(content_process_table[i].name, content_type_obj->valuestring) == 0) {
            content_process_table[i].func(content_obj);
            break;
        }
    }

process_end:
    if (root) {
        cJSON_Delete(root);
    }
}

static bool is_audio_book_pang(const cJSON *root)
{
    const cJSON *content_type = cJSON_GetObjectItem(root, "contentType");
    const cJSON *content = cJSON_GetObjectItem(root, "content");
    const cJSON *event_type = cJSON_GetObjectItem(content, "eventType");

    return cJSON_IsString(content_type) && content_type->valuestring &&
           strcmp(content_type->valuestring, T_BOOK) == 0 &&
           cJSON_IsString(event_type) && event_type->valuestring &&
           strcmp(event_type->valuestring, ET_B_PANG) == 0;
}

/* ── WS DATA frame entry point ───────────────────────────────────────────── */

static void ws_handle_text(const esp_websocket_event_data_t *data)
{
    if (!s_text_data) {
        joyinside_log_err(TAG, "TEXT frame before ai_session_init, drop.");
        return;
    }
    if (data->payload_len > WS_FRAME_MAX) {
        joyinside_log_warn(TAG, "WS text frame too large (%d > %d), drop.", data->payload_len, WS_FRAME_MAX);
        return;
    }
    if ((data->data_len + s_text_data_len) >= WS_FRAME_MAX) {
        joyinside_log_warn(TAG, "recv json too large, drop accumulated data.");
        s_text_data_len = 0;
        return;
    }

    memcpy(s_text_data + s_text_data_len, data->data_ptr, data->data_len);
    s_text_data_len += data->data_len;
    s_text_data[s_text_data_len] = '\0';

    char *parse_ptr = NULL;
    while (1) {
        cJSON *root_obj = cJSON_ParseWithOpts((const char *)s_text_data, (const char **)&parse_ptr, 1);
        if (root_obj) {
            /* Dump this frame except the per-second AUDIO_BOOK_PANG heartbeat. */
            char saved = *parse_ptr;
            *parse_ptr = '\0';
            if (!is_audio_book_pang(root_obj)) {
                joyinside_json_dump(TAG, s_text_data);
            }
            *parse_ptr = saved;
            cloud_recv_process(root_obj);
            s_text_data_len -= (int)(parse_ptr - s_text_data);
            if (s_text_data_len > 0) {
                memmove(s_text_data, parse_ptr, s_text_data_len);
            } else {
                break;
            }
        } else {
            if (s_text_data_len == WS_FRAME_MAX) {
                s_text_data_len = 0;
            }
            joyinside_log_debug(TAG, "accumulated buffer not yet a complete json.");
            break;
        }
    }
}

static void ws_handle_binary(const esp_websocket_event_data_t *data)
{
    if (s_chat_exited) {
        return;   /* turn already ended (VOICE_CHAT_EXIT): drop the trailing TTS mp3 */
    }
    /* Stream cloud TTS mp3: refresh the silence window, feed the player in
       DRV_US673_FEED_MAX_LEN chunks, then notify the book start gate. */
    ai_chat_timer_tick();

    const uint8_t *p = (const uint8_t *)data->data_ptr;
    int remaining = data->data_len;
    while (remaining > 0) {
        int chunk = remaining > DRV_US673_FEED_MAX_LEN ? DRV_US673_FEED_MAX_LEN : remaining;
        drv_us673_play_feed(p, chunk);
        p += chunk;
        remaining -= chunk;
    }
    if (data->data_len > 0) {
        ai_book_on_tts_audio();
    }
}

void ai_session_on_ws_data(const esp_websocket_event_data_t *data)
{
    if (!data) {
        return;
    }
    if (drv_us673_is_ota_running() &&
        (data->op_code == 0x00 || data->op_code == WS_TRANSPORT_OPCODES_TEXT ||
         data->op_code == WS_TRANSPORT_OPCODES_BINARY)) {
        s_text_data_len = 0;
        return;
    }
    switch (data->op_code) {
    case 0x00:   /* continuation frame */
        break;
    case WS_TRANSPORT_OPCODES_TEXT:     /* 0x01 */
        ws_handle_text(data);
        break;
    case WS_TRANSPORT_OPCODES_BINARY:   /* 0x02 */
        ws_handle_binary(data);
        break;
    case WS_TRANSPORT_OPCODES_PING:     /* 0x09 */
        joyinside_log_info(TAG, "recv ping frame.");
        break;
    case WS_TRANSPORT_OPCODES_PONG:     /* 0x0A */
        break;
    case 0x08:   /* close */
        joyinside_log_info(TAG, "recv close frame.");
        break;
    default:
        break;
    }
}

esp_err_t ai_session_init(void)
{
    s_chat_ready = false;
    s_chat_exited = false;
    s_text_data_len = 0;

    if (s_text_data) {
        return ESP_OK;
    }
    s_text_data = (char *)app_mem_alloc_psram(WS_FRAME_MAX);
    if (!s_text_data) {
        joyinside_log_err(TAG, "OOM allocating %d B WS frame buffer.", WS_FRAME_MAX);
        return ESP_ERR_NO_MEM;
    }
    app_mem_pool_register("ai_session_frame", s_text_data, WS_FRAME_MAX);
    return ESP_OK;
}
