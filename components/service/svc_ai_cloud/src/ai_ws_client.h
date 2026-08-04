/*
 * AI dialog WebSocket client lifecycle: lazy creation, signed-URL connect,
 * link-state events on the app_event bus. ai_ws_client_connect() is blocking —
 * call from a service task, never an event-bus handler.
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
 * @note   Reads NVS credentials, builds the signed auth URL, starts the client;
 *         link state arrives via app_event. Requires a provisioned botid.
 *
 * @return ESP_OK (result via app_event), ESP_ERR_INVALID_STATE, ESP_FAIL,
 *         or a set_uri/start failure code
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
 * @note   True from a successful start until the next terminal event. Use this
 *         (not is_connected) to debounce reconnect requests.
 *
 * @return true while connecting or connected, false when idle/down
 */
bool ai_ws_client_is_active(void);

/**
 * @brief  Send one binary (opus uplink) message over the AI dialog WebSocket
 *
 * @note   The library serialises all senders internally — do NOT add an app-level
 *         lock. Blocks up to ~6s; never from an esp_timer callback.
 *
 * @param[in]  data  Buffer to send (copied/sent synchronously)
 * @param[in]  len   Byte count (> 0)
 *
 * @return ESP_OK, ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_STATE (not connected), ESP_FAIL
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
