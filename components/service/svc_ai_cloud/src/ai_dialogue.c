/*
 * ai_dialogue.c — dialogue/audio-linkage AT bridge. See ai_dialogue.h.
 *
 * Clean-room port of the reference dialogue path split across main.c
 * (set_chat_status / protocol_write_talk_status) and protocol.c
 * (protocol_read_local_dialogue / protocol_inter_local_dialogue / protocol_audio_
 * enable / protocol_audio_stop / protocol_audio_tts_enable / protocol_text_to_
 * speech / protocol_write_tts_sentence / protocol_write_asr_text).
 */

#include "ai_dialogue.h"

#include <string.h>

#include "joyinside_log.h"

#include "app_mem.h"
#include "drv_at_uart.h"
#include "drv_us673.h"
#include "ai_outbound.h"
#include "ai_session.h"
#include "ai_book.h"
#include "ai_chat_timer.h"
#include "svc_dev_info.h"

static const char *TAG = "ai_dialogue";

/* Inbound REQ / outbound RSP ids (module <-> us). Wire-fixed by the module fw. */
#define AT_CMD_DIALOGUE_STATUS_REQ   0x0405
#define AT_CMD_DIALOGUE_STATUS_RSP   0x8405
#define AT_CMD_AUDIO_INTERUPTION_REQ 0x0406
#define AT_CMD_AUDIO_INTERUPTION_RSP 0x8406
#define AT_CMD_MIC_ENABLE_REQ        0x0409
#define AT_CMD_MIC_ENABLE_RSP        0x8409
#define AT_CMD_AUDIO_STOP_REQ        0x040a
#define AT_CMD_AUDIO_STOP_RSP        0x840a
#define AT_CMD_TTS_ENABLE_REQ        0x040b
#define AT_CMD_TTS_ENABLE_RSP        0x840b
#define AT_CMD_TEXT2SPEECH_REQ       0x040E
#define AT_CMD_TEXT2SPEECH_RSP       0x840E

/* Outbound notify ids (device -> module). */
#define AT_CMD_WRITE_DIALOGUE_STATUS 0x0407
#define AT_CMD_TTS_SENTENCE          0x0408
#define AT_CMD_ASR_TEXT              0x040F

/* WRITE_DIALOGUE_STATUS payload (uart_chat_status_t): OVER=0, START=1. */
#define AT_CHAT_OVER   0
#define AT_CHAT_START  1

/* Per-frame subtitle payload cap. Must not exceed the AT frame limit
   (AT_UART_PAYLOAD_MAX): drv_at_uart_raw_send silently rejects any len above it,
   so oversized chunks would be dropped whole. Reused directly to avoid drift
   (the reference PROTOCOL_PAYLOAD_MAX_SZIE was 512, but this transport caps at
   500). */
#define AT_SUBTITLE_CHUNK  AT_UART_PAYLOAD_MAX

/* Dialogue turn open, and subtitle forwarding gate. See header for the threading
   rationale — both are single-definitive-value writers, no lock. tts_forward
   defaults off, matching the reference _global->audio_tts_enable = 0. */
static volatile bool s_in_chat;
static volatile bool s_tts_forward;

void ai_dialogue_set_active(bool active)
{
    if (s_in_chat == active) {
        return;   /* no edge -> no duplicate WRITE_DIALOGUE_STATUS */
    }
    s_in_chat = active;
    uint8_t status = active ? AT_CHAT_START : AT_CHAT_OVER;
    drv_at_uart_raw_send(AT_CMD_WRITE_DIALOGUE_STATUS, &status, 1);
}

bool ai_dialogue_is_active(void)
{
    return s_in_chat;
}

void ai_dialogue_end_session(bool send_interrupt)
{
    /* Abort the audiobook first: session-end is the shared teardown funnel, and a
       still-alive book task keeps its 1s download/ping loop writing MP3 into the
       shared US673 play ring — it would collide with the voice_exit prompt over
       the play channel and restart PLAY_CLOUD (US673 0x020d storm). Mirrors the
       reference's set_chat_status(false) -> audio_book_stop(). Use ai_book_abort
       (not ai_book_stop) so a wake-armed resume context survives — a timeout /
       chat-exit that ends a content-less round must still be able to resume the
       book afterwards (ai_book_resume, called by the caller). Mirrors reference
       intent; the reference cleared ctx here too and lost resume on timeout. */
    ai_book_abort();
    /* Stop honouring uplink: ESP-side drop + source EXIT_WAKE_UP (lesson #6). */
    drv_us673_set_chat_active(false);
    drv_us673_mic_stop();
    ai_session_clear_ready();
    if (send_interrupt) {
        ai_outbound_send_interrupt();
    }
    ai_dialogue_set_active(false);   /* OVER notify on the edge */
    drv_us673_encode_reset();
    drv_us673_play_reset();
    ai_chat_timer_stop();            /* extinguish the tick-armed one-shot */
}

void ai_dialogue_set_tts_forward(bool enable)
{
    s_tts_forward = enable;
    /* Persist so the gate survives reboot (reference: audio_tts_enable() ->
       set_info_by_key(tts_e)). 1-byte uint8, matching the legacy on-flash format
       so existing units keep their setting across an OTA. */
    uint8_t v = enable ? 1 : 0;
    dev_info_set(KV_AUDIO_TTS_ENABLE, &v, sizeof(v));
}

void ai_dialogue_init(void)
{
    /* Restore the persisted gate (reference: boot-time get_info_by_key(tts_e)).
       Absent key leaves s_tts_forward at its default (off). */
    uint8_t v = 0;
    if (dev_info_get(KV_AUDIO_TTS_ENABLE, (char *)&v, sizeof(v)) == ESP_OK) {
        s_tts_forward = v ? true : false;
    }
}

static void subtitle_send(uint16_t cmd, const char *text, int len)
{
    if (!s_tts_forward || !text || len <= 0) {
        return;
    }
    for (int off = 0; off < len; off += AT_SUBTITLE_CHUNK) {
        int chunk = len - off;
        if (chunk > AT_SUBTITLE_CHUNK) {
            chunk = AT_SUBTITLE_CHUNK;
        }
        drv_at_uart_raw_send(cmd, (const uint8_t *)(text + off), (uint16_t)chunk);
    }
}

void ai_dialogue_forward_tts(const char *text, int len)
{
    subtitle_send(AT_CMD_TTS_SENTENCE, text, len);
}

void ai_dialogue_forward_asr(const char *text, int len)
{
    subtitle_send(AT_CMD_ASR_TEXT, text, len);
}

/* ── Inbound command handler (AT RX task) ─────────────────────────────────── */

static void handle_mic_enable(const uint8_t *payload, uint16_t len)
{
    /* Ack first (reference order), then apply only on a real change. Mirrors the
       clean-room volume pattern: a module-initiated write applies locally but is
       not pushed back to the cloud (the cloud re-reads it on the next notify-all;
       the reference's notify-back to the module was itself commented out). The
       cloud-initiated write path (iot_spec) is what emits AUDIO_ENABLE_NOTIFY. */
    drv_at_uart_raw_send(AT_CMD_MIC_ENABLE_RSP, NULL, 0);
    if (!payload || len < 1) {
        joyinside_log_warn(TAG, "MIC_ENABLE: empty payload");
        return;
    }
    bool enable = payload[0] ? true : false;
    if (enable == drv_us673_get_wake_enable()) {
        return;
    }
    drv_us673_set_wake_enable(enable);
    joyinside_log_info(TAG, "MIC_ENABLE: audio_enable=%d", (int)enable);
}

static void handle_text_to_speech(const uint8_t *payload, uint16_t len)
{
    uint8_t status = 0;
    if (!payload || len == 0) {
        status = 1;
        drv_at_uart_raw_send(AT_CMD_TEXT2SPEECH_RSP, &status, 1);
        return;
    }
    /* Interrupt any in-flight reply and clear the player, then ask the cloud to
       speak the text (1:1 with joyinside_cloud_text_to_speech). */
    ai_outbound_send_interrupt();
    drv_us673_play_reset();

    char *str = (char *)app_mem_alloc_psram((size_t)len + 1);
    if (!str) {
        joyinside_log_err(TAG, "TEXT2SPEECH: OOM (%u B)", (unsigned)len + 1);
        status = 1;
        drv_at_uart_raw_send(AT_CMD_TEXT2SPEECH_RSP, &status, 1);
        return;
    }
    memcpy(str, payload, len);
    str[len] = '\0';
    if (ai_outbound_text_to_speech(str) != ESP_OK) {
        status = 1;
    }
    app_mem_free(str);
    drv_at_uart_raw_send(AT_CMD_TEXT2SPEECH_RSP, &status, 1);
}

void ai_dialogue_on_at_frame(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx)
{
    (void)ctx;
    switch (action_id) {
    case AT_CMD_DIALOGUE_STATUS_REQ: {
        uint8_t s = s_in_chat ? 1 : 0;
        drv_at_uart_raw_send(AT_CMD_DIALOGUE_STATUS_RSP, &s, 1);
        break;
    }
    case AT_CMD_AUDIO_INTERUPTION_REQ:
        ai_outbound_send_interrupt();
        drv_at_uart_raw_send(AT_CMD_AUDIO_INTERUPTION_RSP, NULL, 0);
        break;
    case AT_CMD_MIC_ENABLE_REQ:
        handle_mic_enable(payload, len);
        break;
    case AT_CMD_AUDIO_STOP_REQ:
        /* Module-initiated turn stop. The legacy protocol carried a 1-byte
           payload (notify_voice_num) selecting a numbered voice_exit_N prompt
           on the subsequent chat-timeout exit; that numbered-prompt mechanism
           is intentionally NOT ported. Exit prompts are played only on the
           natural silence-timeout path (on_chat_timeout -> voice_exit.mp3);
           this AUDIO_STOP and the cloud's VOICE_CHAT_EXIT tear the session down
           without a prompt, matching the legacy chat_timeout vs CHAT_EXIT split.
           The AT protocol is already public, so partners may still send a
           payload byte: we ignore it (never read past len) rather than act on it. */
        if (s_in_chat) {
            ai_dialogue_end_session(true);
        }
        drv_at_uart_raw_send(AT_CMD_AUDIO_STOP_RSP, NULL, 0);
        break;
    case AT_CMD_TTS_ENABLE_REQ:
        if (payload && len >= 1) {
            ai_dialogue_set_tts_forward(payload[0] ? true : false);
            joyinside_log_info(TAG, "TTS_ENABLE: subtitle forward=%d", (int)(payload[0] ? 1 : 0));
        }
        drv_at_uart_raw_send(AT_CMD_TTS_ENABLE_RSP, NULL, 0);
        break;
    case AT_CMD_TEXT2SPEECH_REQ:
        handle_text_to_speech(payload, len);
        break;
    default:
        joyinside_log_warn(TAG, "Unhandled dialogue command 0x%04X", action_id);
        break;
    }
}
