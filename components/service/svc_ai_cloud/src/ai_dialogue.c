/*
 * Dialogue/audio-linkage AT bridge. Owns the turn-open flag, subtitle forwards
 * and the inbound dialogue-command handler. See ai_dialogue.h.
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
#include "at_cmd_ids.h"

static const char *TAG = "ai_dialogue";

/* WRITE_DIALOGUE_STATUS payload (uart_chat_status_t): OVER=0, START=1. */
#define AT_CHAT_OVER   0
#define AT_CHAT_START  1

/* Per-frame subtitle chunk cap: must not exceed AT_UART_PAYLOAD_MAX, or the
   frame is dropped whole. */
#define AT_SUBTITLE_CHUNK  AT_UART_PAYLOAD_MAX

/* Turn-open flag and subtitle gate: single-definitive-value writers, no lock.
   tts_forward defaults off. */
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
    /* Abort the audiobook first (shared play ring); use ai_book_abort so a
       wake-armed resume context survives for ai_book_resume. */
    ai_book_abort();
    /* Stop uplink: ESP-side drop + source EXIT_WAKE_UP. */
    drv_us673_set_chat_active(false);
    drv_us673_mic_stop();
    ai_session_clear_ready();
    /* 关下行门:丢弃已结束轮的迟到 ASR/TTS/音频帧(下次 SERVER_VOICE_CHAT_UPDATED 重开) */
    ai_session_set_chat_exited(true);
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
    /* Persist as 1-byte uint8 (legacy on-flash format) so the gate survives reboot/OTA. */
    uint8_t v = enable ? 1 : 0;
    dev_info_set(KV_AUDIO_TTS_ENABLE, &v, sizeof(v));
}

void ai_dialogue_init(void)
{
    /* Restore the persisted gate; absent key leaves the default (off). */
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
    /* Ack first, then apply only on a real change. Module-initiated writes are
       local only — the cloud re-reads on its next notify-all. */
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
    /* Interrupt any in-flight reply, clear the player, ask the cloud to speak. */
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
        /* Module-initiated turn stop: tear the session down without a prompt.
           Legacy numbered-prompt payload is intentionally not ported; any
           payload byte is ignored (never read past len). */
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
