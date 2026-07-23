/*
 * app_runtime.h — brings the framework core online.
 *
 * app_main powers the board, registers services, then hands control here:
 * app_runtime_init() stands up the core primitives (memory, event bus, KV,
 * timer); app_runtime_run() initialises/starts all registered services and
 * enters the event loop.
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Initialise core framework primitives
 *
 * @note   Order: NVS flash → KV → memory policy → event bus → software timer.
 *         Call once, before registering services.
 *
 * @return
 *       - ESP_OK    On success
 *       - ESP_FAIL  If a core primitive failed to initialise
 */
esp_err_t app_runtime_init(void);

/**
 * @brief  Initialise + start all registered services, then run the event loop
 *
 * @note   Does not return; the calling task becomes the event-dispatch task.
 *         Register all services before calling.
 */
void app_runtime_run(void);

#ifdef __cplusplus
}
#endif
