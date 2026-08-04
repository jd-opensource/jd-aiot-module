/*
 * Dialogue/audio-linkage AT bridge. Owns the turn-open flag (s_in_chat), the
 * WRITE_DIALOGUE_STATUS notify, TTS/ASR subtitle forwards and the inbound
 * command handler. Volatile flags, no lock — each writer sets a definitive value.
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
 * @note   Idempotent; non-blocking (volatile store + AT enqueue), any task.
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
 * @note   Stops uplink, drops the ready gate, clears player/session state, sends
 *         the OVER notify. Non-blocking.
 *
 * @param[in]  send_interrupt  Also send CLIENT_INTERRUPT. Pass false on the WS
 *                             DATA task (VOICE_CHAT_EXIT) to avoid a re-entrant send.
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
 * @note   No-op unless forwarding enabled; long text split into <=512-byte frames.
 */
void ai_dialogue_forward_tts(const char *text, int len);

/**
 * @brief  Forward one ASR text to the module screen (ASR_TEXT 0x040F)
 *
 * @note   No-op unless forwarding enabled; long text split into <=512-byte frames.
 */
void ai_dialogue_forward_asr(const char *text, int len);

/**
 * @brief  Inbound dialogue-command handler (registered via svc_at_uart)
 *
 * @note   Runs on the AT RX task; sends each AT response itself.
 */
void ai_dialogue_on_at_frame(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx);

#ifdef __cplusplus
}
#endif
