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

#ifdef __cplusplus
}
#endif
