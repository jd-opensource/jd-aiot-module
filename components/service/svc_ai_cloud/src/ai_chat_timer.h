/*
 * ai_chat_timer.h — dialog silence/timeout watchdog (svc_ai_cloud internal).
 *
 * A 15s silence window for the AI dialog. ai_chat_timer_tick() is called from
 * the WS task whenever real inbound data arrives (BINARY/TTS_COMPLETE/ASR…) to
 * (re)arm the window; it is a non-blocking esp_timer_start_once. When the window
 * elapses the private esp_timer fires on the shared esp_timer task and only
 * notifies a dedicated low-priority worker (lesson #15: never do blocking
 * WS/CIAS writes in an esp_timer callback). The worker then decides:
 *
 *   - drv_us673_is_playing() still true  → reschedule and wait for the reply to
 *     drain (lesson #4: do not cut the tail audio), bounded so a stuck/dead
 *     session self-terminates instead of being kept alive forever.
 *   - otherwise                          → invoke the injected on_timeout to
 *     really end the session.
 *
 * This module only provides the mechanism. The actual teardown done by
 * on_timeout (set_chat_active(false) / EXIT_WAKE_UP / B3 interrupt-write) is
 * supplied by the session layer (WO-02/05).
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Session-timeout teardown callback
 *
 * @note   Invoked from the dedicated worker task (never the esp_timer task), so
 *         it may perform blocking WS/CIAS writes. Called once when the silence
 *         window has elapsed and playback has drained (or a dead session is
 *         force-terminated).
 */
typedef void (*ai_chat_timer_timeout_cb_t)(void);

/**
 * @brief  Create the private silence timer and its dedicated worker task
 *
 * @param[in]  on_timeout  Teardown callback run on the worker when the session
 *                         times out; must be non-NULL
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    If on_timeout is NULL
 *       - ESP_ERR_INVALID_STATE  If already initialised
 *       - ESP_ERR_NO_MEM         If the timer or worker task could not be created
 *       - (other esp_err_t)      Underlying create failure code
 */
esp_err_t ai_chat_timer_init(ai_chat_timer_timeout_cb_t on_timeout);

/**
 * @brief  (Re)arm the 15s silence window
 *
 * @note   Non-blocking; safe to call from the WS task on every real inbound
 *         activity. Only call on genuine activity — do not use it to
 *         unconditionally keep a dead session alive (lesson #4).
 */
void ai_chat_timer_tick(void);

/**
 * @brief  Stop the silence window
 *
 * @note   Cancels any pending fire and clears the reschedule state. Call on
 *         session end / deinit. Safe to call when not armed.
 */
void ai_chat_timer_stop(void);

#ifdef __cplusplus
}
#endif
