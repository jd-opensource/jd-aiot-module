/*
 * ai_session.c — AI dialog session state machine (svc_ai_cloud internal).
 *
 * Faithful clean-room port of the reference WS data path
 * (temp_code/main/joyinside_ai_cloud/joyinside.c): frame accumulation + spliced
 * JSON parse, contentType dispatch, the 11 EVENT handlers, and BINARY -> player
 * feed. Cross-boundary actions go through the frozen contracts only:
 *   - drv_us673_* for the single downstream player channel (WO-01)
 *   - ai_chat_timer_tick() to refresh the 15 s silence window (WO-03)
 *
 * Everything here runs on the single esp_websocket_client task, so the
 * accumulation buffer and chat-ready gate need no locking.
 */

#include "ai_session.h"

#include <string.h>

#include "sdkconfig.h"       /* CONFIG_WAKEUP_WORD */

#include "joyinside_log.h"

#include "cJSON.h"

#include "app_mem.h"
#include "ai_chat_timer.h"   /* frozen contract (WO-03): ai_chat_timer_tick() */
#include "ai_outbound.h"     /* frozen contract (WO-03): CLIENT_INTERRUPT (wake-word dedup) */
#include "ai_dialogue.h"     /* batch 6: subtitle forward + session-end funnel */
#include "drv_us673.h"       /* frozen contract (WO-01): play channel + DRV_US673_FEED_MAX_LEN */
#include "ai_book.h"         /* B4: AUDIO_BOOK down-link routing + resume */

static const char *TAG = "ai_session";

/* Max size of one accumulated WS text stream before it is dropped. Matches the
   reference WS_FRAME_MAX so oversized/garbled frames self-recover. */
#define WS_FRAME_MAX (24 * 1024 + 512)

/* Wake word for single-turn dedup. MUST match the US673 KWS model (changing it
   requires a matching US673 firmware). Single source of truth is CONFIG_WAKEUP_WORD
   (main/Kconfig.projbuild); do not hardcode the literal here. */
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

/* Session-ready gate: set once SERVER_VOICE_CHAT_UPDATED arrives. Read by the
   (B3) uplink send path as its go/no-go flag; written only on the WS task. */
static volatile bool s_chat_ready;

/* Cloud-exit gate: set once VOICE_CHAT_EXIT arrives, cleared on the next
   SERVER_VOICE_CHAT_UPDATED. While set, the WS down-link drops cloud TTS
   (binary mp3 frames + TTS_* / COMPLETE / INTERRUPT / ASR events) so the
   cloud's trailing farewell reply neither plays nor re-arms the silence
   timer — the turn is already over. WS-task single writer/reader, no lock. */
static volatile bool s_chat_exited;

bool ai_session_is_chat_ready(void)
{
    return s_chat_ready;
}

void ai_session_clear_ready(void)
{
    s_chat_ready = false;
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

/* True when the ASR text, after skipping punctuation/space/ASCII, is nothing but
   the wake word repeated an integer number of times (>= 1). Only CJK basic-block
   Han (lead 0xE4..0xE9) participates; anything else is skipped. Ported from the
   reference asr_is_wakeword_only. */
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
    /* Session ready: open the gate and mark the dialog active on the driver so it
       stops discarding uplink PCM. The pre-ready first utterance is held in the
       driver's encode queue and flushed naturally by the uplink send task
       (WO-04) once the gate opens — no explicit kick needed. */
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
    joyinside_log_info(TAG, "TTS_COMPLETE: reply fully queued, let US673 drain");
    /* Reply fully queued: let US673 drain the ring then emit END (lesson #2 —
       never play_end here). Refresh the silence window on real activity. */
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
    /* Dialog round finished. If a book was wake-interrupted earlier this round,
       resume it from the breakpoint (no-op otherwise). Runs on the WS task, same
       context as ai_book set_params/play, so no extra synchronisation. */
    ai_book_resume();
}

static void e_interrupted_func(cJSON *eventData_obj)
{
    (void)eventData_obj;
    /* CALL_AGENT_INTERRUPTED: cloud signals the previous round was interrupted
       (e.g. barge-in). Reference only sets a CHAT_INTERRUPT event here and NEVER
       clears chat_ready — chat_ready is connection-scoped (cleared only on
       WS down / new connect), not round-scoped. Clearing it here would close the
       uplink gate mid-session, so the next user utterance (still inside the 15s
       silence window, mic still open) gets dropped at ai_uplink and never reaches
       the cloud as ASR — i.e. multi-turn dialogue breaks. */
    joyinside_log_info(TAG, "CALL_AGENT_INTERRUPTED (round-level; chat_ready left open)");
}

static void e_interrupt_func(cJSON *eventData_obj)
{
    (void)eventData_obj;
    if (s_chat_exited) {
        return;   /* turn already ended: no previous round playback to tear down */
    }
    /* Cloud sends INTERRUPT before each new reply: tear down the previous
       round's playback. Both entries carry the driver's is-cloud-owner guard
       (contract / lesson #1), so this never truncates a wake-taken new session. */
    joyinside_log_info(TAG, "INTERRUPT: reset previous round playback");
    drv_us673_play_reset();
    drv_us673_play_end();
}

static void e_chat_exit_func(cJSON *eventData_obj)
{
    (void)eventData_obj;
    /* VOICE_CHAT_EXIT: cloud ended the turn. Close the down-link gate FIRST so the
       cloud's trailing farewell TTS (binary mp3 + the TTS_SENTENCE_START,
       TTS_COMPLETE, COMPLETE, INTERRUPT, ASR events that arrive after EXIT) is
       dropped at the WS entry — neither played nor allowed to re-arm the silence
       timer (otherwise the turn lingers ~15s until the timeout path fires). Then
       tear down through the shared funnel so s_in_chat clears and
       WRITE_DIALOGUE_STATUS(OVER) fires (1:1 with the reference, where cloud-exit
       reaches set_chat_status(false) via the timer). Runs on the WS DATA task, so
       pass send_interrupt=false — the cloud already exited and a re-entrant WS
       send here must be avoided. All steps are non-blocking (single-byte stores +
       CIAS/AT enqueue). Finally queue the local exit prompt: the prompt task
       interrupts any in-flight cloud playback and clears the ring itself (same
       path on_chat_timeout uses), so this lands cleanly even if end_session's
       play_reset was a no-op (stale round). */
    s_chat_exited = true;
    ai_dialogue_end_session(false);
    if (ai_book_has_resume_pending()) {
        /* This turn interrupted a book (wake) and the cloud exited without a new
           book command: resume the book from the breakpoint instead of the
           voice_exit chirp. end_session already aborted the download while keeping
           the resume context (ai_book_abort). s_chat_exited stays true — the WS
           down-link gate must stay closed for the trailing farewell events; the
           resumed book streams over its own CDN path, not the WS down-link. */
        ai_book_resume();
    } else {
        drv_us673_play_prompt("voice_exit.mp3");
    }
    joyinside_log_info(TAG, "VOICE_CHAT_EXIT: session torn down");
}

static void e_call_end_func(cJSON *eventData_obj)
{
    (void)eventData_obj;
    /* CALL_INTENT_END_EVENT: no-op, faithful to reference. */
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
    /* roundId lives at content level; log it on the dispatch line so each TTS
       lines up with the cloud round. */
    cJSON *roundId_obj = cJSON_GetObjectItem(content_obj, "roundId");
    const char *round_id = (roundId_obj && cJSON_IsString(roundId_obj) && roundId_obj->valuestring)
                           ? roundId_obj->valuestring : "";

    for (int i = 0; i < sizeof(event_process_table) / sizeof(process_table_t); i++) {
        if ((strlen(event_process_table[i].name) == strlen(type_obj->valuestring)) &&
            (strncmp(type_obj->valuestring, event_process_table[i].name, strlen(event_process_table[i].name)) == 0)) {
            if (round_id[0]) {
                joyinside_log_info(TAG, "event %s roundId=%s", event_process_table[i].name, round_id);
            } else {
                joyinside_log_info(TAG, "event %s", event_process_table[i].name);
            }
            event_process_table[i].func(event_data);
        }
    }
}

static void d_tts_func(cJSON *audio_obj)
{
    /* Inline base64 TTS audio path is unused (streaming TTS arrives as BINARY
       frames). Parse + log only, faithful to the reference stub. */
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
    cJSON *roundId_obj = cJSON_GetObjectItem(content_obj, "roundId");
    const char *round_id = (roundId_obj && cJSON_IsString(roundId_obj) && roundId_obj->valuestring)
                           ? roundId_obj->valuestring : "";
    joyinside_log_info(TAG, "ASR(%d) roundId=%s: %s", (int)strlen(text_obj->valuestring), round_id, text_obj->valuestring);

    /* Forward the recognised text to the module screen (gated by TTS_ENABLE). */
    ai_dialogue_forward_asr(text_obj->valuestring, (int)strlen(text_obj->valuestring));

    /* IS_FINAL: user finished this utterance. In single-turn (half-duplex) a
       barge-in also uploads the wake word — if the whole utterance is just the
       wake word, treat it as a pure interrupt (dedup): send CLIENT_INTERRUPT to
       cancel the round the cloud just opened and stay listening, no reply, and
       suppress the ASR-received chirp so a repeated wake word stays silent. Any
       real command falls through to uplink_block_begin, which suppresses uplink
       from now until the reply finishes playing (single-turn half-duplex). */
    if (strncmp(textType_obj->valuestring, "IS_FINAL", strlen(textType_obj->valuestring)) == 0) {
        joyinside_log_debug(TAG, "ASR IS_FINAL");
        if (!drv_us673_is_multi_dialogue() && asr_is_wakeword_only(text_obj->valuestring)) {
            joyinside_log_info(TAG, "single-turn: ASR is wake-word only, pure barge-in, no reply");
            ai_outbound_send_interrupt();
            return;
        }
        /* 1:1 with legacy JOYINISDE_CLOUD_CHAT_ASR_FINAL: chirp the ASR-received
           prompt (s.mp3) the moment the user's utterance is final. Suppressed
           for the wake-word-only barge-in above so a repeated wake word doesn't
           beep; multi-turn always chirps (no wake-word dedup in full-duplex). */
        drv_us673_play_prompt("s.mp3");
        if (!drv_us673_is_multi_dialogue()) {
            drv_us673_uplink_block_begin();
        }
    }
}

static void d_agent_func(cJSON *content)
{
    /* AGENT wrapper of TTS/interrupt events — minimal: recognise the ones we act
       on, ignore the rest. Full sub-dispatch is deferred to B3. */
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

    cJSON *name_obj  = cJSON_GetObjectItem(eventData_obj, "bookName");
    cJSON *cname_obj = cJSON_GetObjectItem(eventData_obj, "chapterName");
    joyinside_log_info(TAG, "book play: %s(%s) chapter=%s(%s) includeTTS=%d",
             cJSON_IsString(name_obj) ? name_obj->valuestring : "?", id_obj->valuestring,
             cJSON_IsString(cname_obj) ? cname_obj->valuestring : "?", chapter_id_obj->valuestring,
             include_tts);

    if (ai_book_set_params(id_obj->valuestring, chapter_id_obj->valuestring,
                           audio_url_obj->valuestring, include_tts) == ESP_OK) {
        ai_book_play();
    }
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
    /* Audiobook down-link (AUDIO_BOOK): dispatch the sub-event to ai_book. Runs on
       the WS task, same context ai_book expects for set_params/play/stop. */
    if (!content_obj) {
        joyinside_log_err(TAG, "AUDIO_BOOK without content obj, drop.");
        return;
    }
    cJSON *type_obj = cJSON_GetObjectItem(content_obj, "eventType");
    if (!type_obj || !cJSON_IsString(type_obj) || type_obj->valuestring == NULL) {
        joyinside_log_debug(TAG, "AUDIO_BOOK without eventType, drop.");
        return;
    }
    /* PANG is the per-second keepalive reply — too noisy to log each one. PLAY/STOP
       are real state changes and stay logged. */
    if (strcmp(type_obj->valuestring, "AUDIO_BOOK_PANG") != 0) {
        joyinside_log_info(TAG, "AUDIO_BOOK recv: eventType=%s", type_obj->valuestring);
    }
    cJSON *event_data = cJSON_GetObjectItem(content_obj, "eventData");
    for (int i = 0; i < sizeof(book_process_table) / sizeof(process_table_t); i++) {
        if ((strlen(book_process_table[i].name) == strlen(type_obj->valuestring)) &&
            (strncmp(type_obj->valuestring, book_process_table[i].name, strlen(book_process_table[i].name)) == 0)) {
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
        if ((strlen(content_process_table[i].name) == strlen(content_type_obj->valuestring)) &&
            (strncmp(content_process_table[i].name, content_type_obj->valuestring, strlen(content_type_obj->valuestring)) == 0)) {
            content_process_table[i].func(content_obj);
            break;
        }
    }

process_end:
    if (root) {
        cJSON_Delete(root);
    }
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
    /* Streaming cloud TTS mp3. Refresh the window, then feed the player in
       chunks bounded by DRV_US673_FEED_MAX_LEN (over-limit is silently dropped
       by the driver — the split is the caller's responsibility, per contract).
       Notify the audiobook start gate only after the frame has been queued to the
       player, so the waiter never observes the TTS marker before playable data. */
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
