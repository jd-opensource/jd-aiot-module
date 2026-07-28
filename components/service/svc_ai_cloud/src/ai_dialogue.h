/*
 * ai_dialogue.h — dialogue/audio-linkage AT bridge (svc_ai_cloud internal).
 *
 * Owns the device-side dialogue state exposed to / driven by the module over the
 * AT control-plane (UART1):
 *   - the "a turn is open" flag (s_in_chat) that the wake orchestrator reads to
 *     choose barge-in vs fresh session-begin, and that DIALOGUE_STATUS reports;
 *   - the WRITE_DIALOGUE_STATUS (0x0407) START/OVER notify on every turn edge;
 *   - the TTS_SENTENCE (0x0408) / ASR_TEXT (0x040F) subtitle forwards, gated by a
 *     subtitle-enable flag toggled by TTS_ENABLE (0x040b);
 *   - the inbound dialogue command handler registered with svc_at_uart
 *     (DIALOGUE_STATUS / AUDIO_INTERUPTION / MIC_ENABLE / AUDIO_STOP / TTS_ENABLE
 *     / TEXT2SPEECH).
 *
 * THREADING: state (s_in_chat / s_tts_forward) is a pair of volatile flags set
 * from the event-pump task (wake), the chat-timer worker (timeout), the WS task
 * (VOICE_CHAT_EXIT), and the AT RX task (commands). Each writer only sets a
 * definitive initial/terminal value; the races are benign and equivalent to the
 * reference _global->chat/audio_tts_enable, so the flags carry no lock. All AT
 * frames go out through drv_at_uart_raw_send (its TX queue is multi-producer
 * safe).
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Set the "dialogue turn open" state and notify the module on a change
 *
 * @note   Idempotent: only a real transition sends WRITE_DIALOGUE_STATUS
 *         (START on true, OVER on false). Non-blocking (volatile store + AT
 *         enqueue), so any task may call it.
 *
 * @param[in]  active  true when a turn opens, false when it ends
 */
void ai_dialogue_set_active(bool active);

/**
 * @brief  Whether a dialogue turn is currently open
 */
bool ai_dialogue_is_active(void);

/**
 * @brief  Tear down the current dialogue turn (shared session-end funnel)
 *
 * @note   Stops uplink at the source, drops the ready gate, clears the player and
 *         session state, and marks the turn ended (OVER notify). Used by the
 *         silence timeout (worker), AUDIO_STOP (AT RX task) and VOICE_CHAT_EXIT
 *         (WS task). All steps are non-blocking.
 *
 * @param[in]  send_interrupt  Send CLIENT_INTERRUPT to the cloud too. Pass false
 *                             when running on the WS DATA task (VOICE_CHAT_EXIT)
 *                             to avoid a re-entrant WS send; the cloud already
 *                             ended the turn in that case.
 */
void ai_dialogue_end_session(bool send_interrupt);

/**
 * @brief  Enable/disable subtitle (TTS/ASR text) forwarding to the module
 */
void ai_dialogue_set_tts_forward(bool enable);

/**
 * @brief  Restore the persisted TTS-forward gate from NVS (call once at startup)
 */
void ai_dialogue_init(void);

/**
 * @brief  Forward one TTS sentence to the module screen (TTS_SENTENCE 0x0408)
 *
 * @note   No-op unless subtitle forwarding is enabled. Long text is split into
 *         <=512-byte frames. Runs on the WS task.
 */
void ai_dialogue_forward_tts(const char *text, int len);

/**
 * @brief  Forward one ASR text to the module screen (ASR_TEXT 0x040F)
 *
 * @note   No-op unless subtitle forwarding is enabled. Long text is split into
 *         <=512-byte frames. Runs on the WS task.
 */
void ai_dialogue_forward_asr(const char *text, int len);

/**
 * @brief  Inbound dialogue-command handler (registered via svc_at_uart)
 *
 * @note   Runs on the drv_at_uart RX task. Handles DIALOGUE_STATUS / AUDIO_
 *         INTERUPTION / MIC_ENABLE / AUDIO_STOP / TTS_ENABLE / TEXT2SPEECH and
 *         sends each AT response itself.
 */
void ai_dialogue_on_at_frame(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx);

#ifdef __cplusplus
}
#endif
