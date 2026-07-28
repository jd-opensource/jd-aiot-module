/*
 * ai_ws_client.h — AI dialog WebSocket client lifecycle (svc_ai_cloud internal).
 *
 * Owns the esp_websocket_client to wss://joyinside.jd.com/soulmate/voiceCall/v4:
 * lazy client creation, credential + signed-URL assembly, connect/disconnect,
 * and the WS event handler that reports link state on the app_event bus
 * (APP_EVT_AI_CLOUD_CONNECTED / _DISCONNECTED / _ERROR).
 *
 * BLOCKING: ai_ws_client_connect() reads NVS and builds a signed URL; call it
 * from a service task, never from an event-bus handler.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Open the AI dialog WebSocket (lazily creating the client)
 *
 * @note   Reads accessKeyID/accessKeySecert/botid from NVS, builds the signed
 *         auth URL and starts the client. CONNECTED/DISCONNECTED/ERROR are then
 *         reported asynchronously via the app_event bus. A botid must already be
 *         provisioned (see ai_auth_ensure_botid).
 *
 * @return
 *       - ESP_OK                 Client started; result arrives via app_event
 *       - ESP_ERR_INVALID_STATE  Missing credentials or URL assembly failed
 *       - ESP_FAIL               Client creation failed
 *       - (other esp_err_t)      set_uri / start failure code
 */
esp_err_t ai_ws_client_connect(void);

/**
 * @brief  Close the AI dialog WebSocket if open
 *
 * @return
 *       - ESP_OK                 Close requested
 *       - ESP_ERR_INVALID_STATE  No client exists
 */
esp_err_t ai_ws_client_disconnect(void);

/**
 * @brief  Report whether the AI dialog WebSocket is currently connected
 *
 * @return true if a client exists and is connected, false otherwise
 */
bool ai_ws_client_is_connected(void);

/**
 * @brief  Report whether a connect is in flight or established
 *
 * @note   Covers the whole [start .. terminal event] window, i.e. true from a
 *         successful start until the next ERROR/DISCONNECTED/CLOSED/FINISH.
 *         Use this (not is_connected) to debounce reconnect requests, since a
 *         connection that is still handshaking is not yet "connected".
 *
 * @return true while connecting or connected, false when idle/down
 */
bool ai_ws_client_is_active(void);

/**
 * @brief  Send one binary (opus uplink) message over the AI dialog WebSocket
 *
 * @note   THREAD SAFETY: esp_websocket_client serialises all senders (this bin
 *         from the AI_SEND task, text from the event-pump/WS task, and the
 *         library's own ping) through its internal transport mutex. Do NOT add
 *         an application-level send lock — it would stack a second lock on the
 *         library's. Loops internally until all @p len bytes are sent. Blocks up
 *         to ~6 s; never call from an esp_timer callback (lesson #15). Drops the
 *         frame (returns non-OK) if the link is not connected.
 *
 * @param[in]  data  Buffer to send (owned by caller; copied/sent synchronously)
 * @param[in]  len   Byte count (> 0)
 *
 * @return
 *       - ESP_OK                 All bytes sent
 *       - ESP_ERR_INVALID_ARG    data NULL or len <= 0
 *       - ESP_ERR_INVALID_STATE  Link not connected
 *       - ESP_FAIL               Short write (partial send)
 */
esp_err_t ai_ws_client_send_bin(const uint8_t *data, int len);

/**
 * @brief  Send one UTF-8 text (control/JSON) message over the AI dialog WebSocket
 *
 * @note   Same threading/blocking contract as ai_ws_client_send_bin().
 *
 * @param[in]  text  NUL-terminated or length-delimited text (owned by caller)
 * @param[in]  len   Byte count to send (> 0)
 *
 * @return Same codes as ai_ws_client_send_bin()
 */
esp_err_t ai_ws_client_send_text(const char *text, int len);

#ifdef __cplusplus
}
#endif
