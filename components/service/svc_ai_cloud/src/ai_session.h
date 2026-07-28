/*
 * ai_session.h — AI dialog session state machine (svc_ai_cloud internal).
 *
 * Consumes WebSocket DATA frames from the AI cloud and drives the downstream
 * playback + session lifecycle:
 *   - TEXT (0x01): accumulate into a private frame buffer, parse the possibly
 *     spliced JSON stream, dispatch by contentType (EVENT/TTS/ASR/AGENT/
 *     ACTIVITY/PONG/AUDIO_BOOK), and — for EVENT — run the per-eventType
 *     handlers (chat-update / tts-complete / interrupt / …).
 *   - BINARY (0x02): stream cloud TTS mp3 to the US673 player in
 *     DRV_US673_FEED_MAX_LEN chunks and refresh the chat-timer window.
 *   - PING/PONG/close: log only.
 *
 * THREADING: every function here runs on the single esp_websocket_client task
 * (WEBSOCKET_EVENT_DATA). The frame-accumulation buffer is touched only by that
 * task and is therefore NOT locked and NOT reentrant.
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
 * @note   Allocates a WS_FRAME_MAX byte buffer in PSRAM via app_mem and
 *         registers it as a resident. Idempotent-safe to call once at service
 *         start; resets the session gate to "not ready".
 *
 * @return
 *       - ESP_OK          On success
 *       - ESP_ERR_NO_MEM  If the frame buffer could not be allocated
 */
esp_err_t ai_session_init(void);

/**
 * @brief  Handle one WebSocket DATA frame (session state-machine entry point)
 *
 * @note   MUST be called only from the WS client task (WEBSOCKET_EVENT_DATA).
 *         data->data_ptr belongs to the WS library and is valid only within the
 *         callback; it is consumed/copied synchronously here.
 *
 * @param[in]  data  The esp_websocket_event_data_t from WEBSOCKET_EVENT_DATA
 */
void ai_session_on_ws_data(const esp_websocket_event_data_t *data);

/**
 * @brief  Whether the dialog session is ready to carry uplink audio
 *
 * @note   Set true on SERVER_VOICE_CHAT_UPDATED, false on exit/interrupt. A
 *         single volatile byte written only on the WS task and read by the
 *         AI_SEND uplink task (WO-04) as its go/no-go gate — unlocked by design.
 *
 * @return true once the cloud has acknowledged the session init, false otherwise
 */
bool ai_session_is_chat_ready(void);

/**
 * @brief  Clear the chat-ready gate (link went down / new connect handshake)
 *
 * @note   Forces the uplink gate closed so the AI_SEND task cannot push opus to
 *         a session that has not (re)confirmed its audio config. Re-opened only
 *         by the next SERVER_VOICE_CHAT_UPDATED. Single volatile-byte store.
 */
void ai_session_clear_ready(void);

#ifdef __cplusplus
}
#endif
