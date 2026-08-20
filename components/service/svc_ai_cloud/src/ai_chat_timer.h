/*
 * Dialog silence/timeout watchdog. tick() re-arms a 15s window from the WS or
 * uplink task; on expiry a worker reschedules while the reply drains (bounded)
 * or invokes the injected on_timeout to end the session.
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Session-timeout teardown callback
 *
 * @note   Invoked from the worker task (not esp_timer), so blocking writes are OK.
 */
typedef void (*ai_chat_timer_timeout_cb_t)(void);

/**
 * @brief  Create the private silence timer and its dedicated worker task
 *
 * @param[in]  on_timeout  Teardown callback run on the worker; must be non-NULL
 *
 * @return ESP_OK, ESP_ERR_INVALID_ARG (NULL), ESP_ERR_INVALID_STATE (already
 *         init), ESP_ERR_NO_MEM, or an underlying create failure
 */
esp_err_t ai_chat_timer_init(ai_chat_timer_timeout_cb_t on_timeout);

/**
 * @brief  (Re)arm the 15s silence window
 *
 * @note   Non-blocking; call on genuine dialog activity only.
 */
void ai_chat_timer_tick(void);

/**
 * @brief  Stop the silence window
 *
 * @note   Cancels any pending fire and clears reschedule state. Safe when unarmed.
 */
void ai_chat_timer_stop(void);

#ifdef __cplusplus
}
#endif
