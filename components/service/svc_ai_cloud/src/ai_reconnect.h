/*
 * Auto-reconnect consumer. On non-deliberate DISCONNECTED/ERROR, schedules an
 * exponential backoff (2s..60s) that posts APP_EVT_CLOUD_CONNECT; the existing
 * connect path debounces via ai_ws_client_is_active()||s_connecting.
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
 * @note   Subscribes to the link-state topics; creates the one-shot backoff timer.
 *         Handlers never block; the timer callback only posts a connect event.
 *
 * @return ESP_OK, ESP_ERR_NO_MEM (timer), or a subscribe failure code
 */
esp_err_t ai_reconnect_init(void);

/**
 * @brief  Suppress / re-enable automatic reconnect (deliberate-close flag)
 *
 * @note   True cancels any pending backoff; the owner reconnects itself then.
 *
 * @param[in]  suppress  true to inhibit reconnect, false to re-enable
 */
void ai_reconnect_suppress(bool suppress);

/**
 * @brief  Whether a reconnect is currently scheduled (backoff pending)
 *
 * @note   Used by ai_book's keepalive to avoid declaring the session dead
 *         while a reconnect may still bring the link back.
 *
 * @return true if a reconnect is pending, false otherwise
 */
bool ai_reconnect_is_pending(void);

#ifdef __cplusplus
}
#endif
