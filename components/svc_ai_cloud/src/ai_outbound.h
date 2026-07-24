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

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Open a dialog turn: mint a new session id and send CLIENT_VOICE_CHAT_UPDATE
 *
 * @note   Generates a fresh mid and sends the minimal audio-config init frame
 *         (input opus/16k, output mp3/16k/frameSizeMs20/enableOpusCbr). The
 *         server answers with SERVER_VOICE_CHAT_UPDATED, which opens the uplink
 *         chat-ready gate. The MCP/deviceToken(JWT) block is intentionally
 *         omitted in B3 (clean-room has no dev_token/JWT provisioning). Uses a
 *         transient 4 KB PSRAM JSON buffer, freed before return.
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

#ifdef __cplusplus
}
#endif
