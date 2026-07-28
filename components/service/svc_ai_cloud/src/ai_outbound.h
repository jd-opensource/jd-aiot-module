/*
 * ai_outbound.h — outbound AI dialog session messages (svc_ai_cloud internal).
 *
 * The client-initiated control frames the AI cloud needs to open and steer a
 * voice turn, ported from the reference audio_message.c
 * (CLIENT_VOICE_CHAT_UPDATE / CLIENT_INTERRUPT). The server only replies with
 * SERVER_VOICE_CHAT_UPDATED — which flips the session's chat-ready gate — after
 * it receives a CLIENT_VOICE_CHAT_UPDATE, so a connected-but-silent client never
 * becomes ready; session_begin() supplies that first frame.
 *
 * All frames are written through the ai_ws_client send contract (WO-02), which
 * is internally serialised; this module adds no send lock. The session id (mid)
 * is written once by session_begin() and only read by send_interrupt(); the wake
 * orchestrator calls them mutually exclusively (begin OR interrupt per wake), so
 * there is no concurrent write.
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
 * @note   Generates a fresh mid and sends the audio-config init frame
 *         (input opus/16k, output mp3/16k/frameSizeMs20/enableOpusCbr) plus the
 *         MCP/deviceToken(JWT) block the JD voiceCall cloud requires. The server
 *         answers with SERVER_VOICE_CHAT_UPDATED, which opens the uplink
 *         chat-ready gate. The deviceToken JWT is keyed by the device token that
 *         the xiot control link derives (iot_msg on get-access-key); if it is not
 *         in KV yet (first turn just after provisioning) the frame falls back to
 *         audio-only and self-heals on the next wake. Uses transient PSRAM JSON
 *         buffers, freed before return.
 *
 * @return
 *       - ESP_OK                 Init frame sent
 *       - ESP_ERR_NO_MEM         JSON buffer allocation failed
 *       - ESP_ERR_INVALID_STATE  WS link not connected
 *       - ESP_FAIL               Send failed
 */
esp_err_t ai_outbound_session_begin(void);

/**
 * @brief  Send CLIENT_INTERRUPT for the current session (barge-in / wake-word dedup)
 *
 * @note   Uses the mid minted by the last ai_outbound_session_begin().
 *
 * @return
 *       - ESP_OK                 Interrupt frame sent
 *       - ESP_ERR_NO_MEM         JSON buffer allocation failed
 *       - ESP_ERR_INVALID_STATE  WS link not connected
 *       - ESP_FAIL               Send failed
 */
esp_err_t ai_outbound_send_interrupt(void);

/**
 * @brief  Ask the cloud to speak an arbitrary text (CLIENT_INPUT_TEXT_TO_SPEECH)
 *
 * @note   Used by the module's TEXT2SPEECH (0x040E) command. Sends the text on
 *         the current session mid; the caller is responsible for interrupting any
 *         in-flight reply first. @p text must be a NUL-terminated UTF-8 string.
 *         The JSON is built in a transient PSRAM buffer sized to the text.
 *
 * @param[in]  text  NUL-terminated text for the cloud to synthesise
 *
 * @return
 *       - ESP_OK                 Frame sent
 *       - ESP_ERR_INVALID_ARG    text is NULL
 *       - ESP_ERR_INVALID_STATE  No session mid minted yet
 *       - ESP_ERR_NO_MEM         JSON buffer allocation failed
 *       - ESP_FAIL               Send/format failed
 */
esp_err_t ai_outbound_text_to_speech(const char *text);

/* ── Audiobook (AUDIO_BOOK) up-link events ────────────────────────────────────
 * Sent by ai_book on the current session mid. Each carries the protocol-required
 * epoch-ms timestamp "t". Return ESP_ERR_INVALID_STATE if no session mid has been
 * minted yet (no active dialog). */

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
