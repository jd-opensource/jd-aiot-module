/*
 * ai_reconnect.h — AI dialog WebSocket auto-reconnect consumer (svc_ai_cloud internal).
 *
 * Closes the reconnect loop that disable_auto_reconnect=true leaves open on the
 * esp_websocket_client (lesson #7: without this a real board never comes back
 * online after a drop). Subscribes to the AI cloud link-state topics on the
 * event-pump task and, on a non-deliberate DISCONNECTED/ERROR, schedules an
 * exponential backoff (2s→4s→…→60s cap) that posts APP_EVT_CLOUD_CONNECT. The
 * actual connect is still performed by the existing on_cloud_connect→connect_task
 * path, which debounces via ai_ws_client_is_active()||s_connecting.
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Wire the auto-reconnect consumer onto the event bus
 *
 * @note   Subscribes to APP_EVT_AI_CLOUD_DISCONNECTED / _ERROR / _CONNECTED and
 *         creates the private one-shot backoff timer. Handlers run on the
 *         event-pump task and never block; the backoff timer callback only
 *         posts APP_EVT_CLOUD_CONNECT (non-blocking, esp_timer-safe).
 *
 * @return
 *       - ESP_OK        On success
 *       - ESP_ERR_NO_MEM  If the backoff timer could not be created
 *       - (other esp_err_t)  Subscribe failure code
 */
esp_err_t ai_reconnect_init(void);

/**
 * @brief  Suppress / re-enable automatic reconnect (deliberate-close flag)
 *
 * @note   Call with true before a deliberate teardown (deinit / factory reset)
 *         so an intentional link close does not trigger a reconnect; this also
 *         cancels any pending backoff. Call with false to re-arm. When
 *         suppressed the owner is responsible for reconnecting itself.
 *
 * @param[in]  suppress  true to inhibit reconnect, false to re-enable
 */
void ai_reconnect_suppress(bool suppress);

#ifdef __cplusplus
}
#endif
