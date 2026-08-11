/*
 * Outbound AI dialog control frames (CLIENT_VOICE_CHAT_UPDATE / CLIENT_INTERRUPT).
 * Sent via ai_ws_client's serialised send path — no extra lock. mid is written
 * once by session_begin() and only read by send_interrupt(), never concurrently.
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Open a dialog turn: mint a new session id and send CLIENT_VOICE_CHAT_UPDATE
 *
 * @note   Sends the audio-config + deviceToken init frame; the server's
 *         SERVER_VOICE_CHAT_UPDATED opens the chat-ready gate. Falls back to
 *         audio-only if the deviceToken JWT is not in KV yet.
 *
 * @return ESP_OK, ESP_ERR_NO_MEM, ESP_ERR_INVALID_STATE (not connected), ESP_FAIL
 */
esp_err_t ai_outbound_session_begin(void);

/**
 * @brief  Send CLIENT_INTERRUPT for the current session (barge-in / wake-word dedup)
 *
 * @note   Uses the mid from the last ai_outbound_session_begin(). Sends a
 *         CLIENT_AUDIO_FINISH first so the cloud drops any buffered audio
 *         for this session; the FINISH is best-effort and never blocks the
 *         INTERRUPT.
 *
 * @return ESP_OK, ESP_ERR_NO_MEM, ESP_ERR_INVALID_STATE (not connected), ESP_FAIL
 */
esp_err_t ai_outbound_send_interrupt(void);

/**
 * @brief  Ask the cloud to speak an arbitrary text (CLIENT_INPUT_TEXT_TO_SPEECH)
 *
 * @note   Uses the current session mid; caller must interrupt in-flight replies.
 *
 * @param[in]  text  NUL-terminated UTF-8 text for the cloud to synthesise
 *
 * @return ESP_OK, ESP_ERR_INVALID_ARG (NULL), ESP_ERR_INVALID_STATE (no mid),
 *         ESP_ERR_NO_MEM, ESP_FAIL
 */
esp_err_t ai_outbound_text_to_speech(const char *text);

/* ── Audiobook (AUDIO_BOOK) up-link events ────────────────────────────────────
 * Sent by ai_book on the current session mid with the epoch-ms "t" timestamp.
 * ESP_ERR_INVALID_STATE if no mid has been minted yet. */

/**
 * @brief  Report chapter playback started (AUDIO_BOOK_PLAY)
 *
 * @param[in]  book_id     bookId
 * @param[in]  chapter_id  chapterId
 *
 * @return ESP_OK on success, else a send/format/state error code
 */
esp_err_t ai_outbound_book_play(const char *book_id, const char *chapter_id);

/**
 * @brief  Report chapter playback stopped (AUDIO_BOOK_STOP)
 *
 * @param[in]  book_id     bookId
 * @param[in]  chapter_id  chapterId
 * @param[in]  progress    seconds played
 * @param[in]  finish      true if the chapter finished naturally (server may advance)
 *
 * @return ESP_OK on success, else a send/format/state error code
 */
esp_err_t ai_outbound_book_stop(const char *book_id, const char *chapter_id, int progress, bool finish);

/**
 * @brief  Send one audiobook keepalive (AUDIO_BOOK_PING)
 *
 * @return ESP_OK on success, else a send/format/state error code
 */
esp_err_t ai_outbound_book_ping(void);

#ifdef __cplusplus
}
#endif
