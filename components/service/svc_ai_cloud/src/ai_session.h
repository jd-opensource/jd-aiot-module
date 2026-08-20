/*
 * AI dialog session state machine. Consumes WS DATA frames: TEXT -> accumulate
 * + JSON dispatch by contentType/eventType; BINARY -> stream TTS mp3 to player.
 * All runs on the single esp_websocket_client task — buffer is not locked.
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "esp_websocket_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Allocate the session's frame-accumulation buffer
 *
 * @note   PSRAM WS_FRAME_MAX buffer; idempotent; resets the ready gate.
 *
 * @return ESP_OK, or ESP_ERR_NO_MEM
 */
esp_err_t ai_session_init(void);

/**
 * @brief  Handle one WebSocket DATA frame (session state-machine entry point)
 *
 * @note   WS client task only; data_ptr valid only within the callback.
 *
 * @param[in]  data  The esp_websocket_event_data_t from WEBSOCKET_EVENT_DATA
 */
void ai_session_on_ws_data(const esp_websocket_event_data_t *data);

/**
 * @brief  Whether the dialog session is ready to carry uplink audio
 *
 * @note   Written only on the WS task, read by the AI_SEND uplink task — unlocked.
 *
 * @return true once the cloud acknowledged session init, false otherwise
 */
bool ai_session_is_chat_ready(void);

/**
 * @brief  Clear the chat-ready gate (link down / new connect handshake)
 *
 * @note   Closes the uplink gate until the next SERVER_VOICE_CHAT_UPDATED.
 */
void ai_session_clear_ready(void);

/**
 * @brief  Set/clear the WS down-link gate (drop trailing frames of an ended round)
 *
 * @note   Set on any session end; cleared internally by the next
 *         SERVER_VOICE_CHAT_UPDATED. WS-task and teardown tasks, unlocked.
 *
 * @param[in]  exited  true to close the gate, false to open it
 */
void ai_session_set_chat_exited(bool exited);

#ifdef __cplusplus
}
#endif
