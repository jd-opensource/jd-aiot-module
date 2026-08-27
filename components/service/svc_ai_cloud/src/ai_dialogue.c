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
    /* 状态变化时更新会话标记并通知模组。 */
    if (s_in_chat == active) {
        return;   /* 无变化时不重复上报 WRITE_DIALOGUE_STATUS */
    }
    s_in_chat = active;
    uint8_t status = active ? AT_CHAT_START : AT_CHAT_OVER;
    drv_at_uart_raw_send(AT_CMD_WRITE_DIALOGUE_STATUS, &status, 1);
}

bool ai_dialogue_is_active(void)
{
    /* 返回当前对话活动状态。 */
    return s_in_chat;
}

void ai_dialogue_end_session(bool send_interrupt)
{
    /* 中止有声书并关闭音频上行。 */
    ai_book_abort();
    drv_us673_set_chat_active(false);
    drv_us673_mic_stop();
    ai_session_clear_ready();
    /* 关闭下行门，丢弃已结束轮次的迟到消息。 */
    ai_session_set_chat_exited(true);
    if (send_interrupt) {
        ai_outbound_send_interrupt();
    }
    /* 通知会话结束并复位编解码和计时状态。 */
    ai_dialogue_set_active(false);
    drv_us673_encode_reset();
    drv_us673_play_reset();
    ai_chat_timer_stop();
}

void ai_dialogue_set_tts_forward(bool enable)
{
    /* 更新字幕转发门并持久化兼容格式。 */
    s_tts_forward = enable;
    uint8_t v = enable ? 1 : 0;
    dev_info_set(KV_AUDIO_TTS_ENABLE, &v, sizeof(v));
}

void ai_dialogue_init(void)
{
    /* 从持久化配置恢复字幕转发门。 */
    uint8_t v = 0;
    if (dev_info_get(KV_AUDIO_TTS_ENABLE, (char *)&v, sizeof(v)) == ESP_OK) {
        s_tts_forward = v ? true : false;
    }
}

static void subtitle_send(uint16_t cmd, const char *text, int len)
{
    /* 校验字幕门和文本。 */
    if (!s_tts_forward || !text || len <= 0) {
        return;
    }
    /* 按 AT 载荷上限分块发送。 */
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
    /* 转发 TTS 字幕。 */
    subtitle_send(AT_CMD_TTS_SENTENCE, text, len);
}

void ai_dialogue_forward_asr(const char *text, int len)
{
    /* 转发 ASR 文本。 */
    subtitle_send(AT_CMD_ASR_TEXT, text, len);
}

/* ── Inbound command handler (AT RX task) ─────────────────────────────────── */

static void handle_mic_enable(const uint8_t *payload, uint16_t len)
{
    /* 先应答，再校验使能参数。 */
    drv_at_uart_raw_send(AT_CMD_MIC_ENABLE_RSP, NULL, 0);
    if (!payload || len < 1) {
        joyinside_log_warn(TAG, "MIC_ENABLE: empty payload");
        return;
    }
    /* 仅在状态变化时更新本地唤醒开关。 */
    bool enable = payload[0] ? true : false;
    if (enable == drv_us673_get_wake_enable()) {
        return;
    }
    drv_us673_set_wake_enable(enable);
    joyinside_log_info(TAG, "MIC_ENABLE: audio_enable=%d", (int)enable);
}

static void handle_text_to_speech(const uint8_t *payload, uint16_t len)
{
    /* 校验文本并返回参数错误。 */
    uint8_t status = 0;
    if (!payload || len == 0) {
        status = 1;
        drv_at_uart_raw_send(AT_CMD_TEXT2SPEECH_RSP, &status, 1);
        return;
    }
    /* 打断当前回复并清空播放器。 */
    ai_outbound_send_interrupt();
    drv_us673_play_reset();

    /* 复制为字符串并请求云端播报。 */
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
    /* 释放临时文本并返回处理结果。 */
    app_mem_free(str);
    drv_at_uart_raw_send(AT_CMD_TEXT2SPEECH_RSP, &status, 1);
}

void ai_dialogue_on_at_frame(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx)
{
    /* 按命令字分派对话控制请求。 */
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
        /* 模组请求停止时结束会话并应答。 */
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
        /* 未识别命令仅记录告警。 */
        joyinside_log_warn(TAG, "Unhandled dialogue command 0x%04X", action_id);
        break;
    }
}
