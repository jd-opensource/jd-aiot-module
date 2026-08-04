/*
 * app_service.h — service registry with a uniform init/start/stop/deinit
 * lifecycle; registration order is the init/start order.
 *
 * LIFECYCLE STATUS: init/start are fully wired (app_runtime_run). stop/deinit
 * are a low-power PREVIEW only — stop_all has no caller and reset/sleep go
 * straight to esp_restart()/esp_deep_sleep_start() in app_system, so do not
 * rely on them running before power-off.
 */

#pragma once

#include "esp_err.h"
#include "joyinside_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Service lifecycle descriptor; NULL phases are skipped
 */
typedef struct app_service {
    const char *name;                    /*!< Stable service name (not copied) */
    esp_err_t (*init)(void *ctx);        /*!< Allocate, subscribe to events, create tasks */
    esp_err_t (*start)(void *ctx);       /*!< Begin operation */
    esp_err_t (*stop)(void *ctx);        /*!< Halt operation (low-power hook) */
    esp_err_t (*deinit)(void *ctx);      /*!< Release everything init acquired */
    void       *ctx;                     /*!< Service-owned context handle */
} app_service_t;

/**
 * @brief  Register a service (descriptor copied; order = init/start order)
 *
 * @return  ESP_OK, ESP_ERR_INVALID_ARG, or JOYINSIDE_ERR_REGISTRY_FULL
 */
esp_err_t app_service_register(const app_service_t *svc);

/**
 * @brief  Call init() on every service, in registration order
 *
 * @return  ESP_OK, or ESP_FAIL if any init failed (all are still attempted)
 */
esp_err_t app_service_init_all(void);

/**
 * @brief  Call start() on every service, in registration order
 *
 * @return  ESP_OK, or ESP_FAIL if any start failed (all are still attempted)
 */
esp_err_t app_service_start_all(void);

/**
 * @brief  Call stop() on every service, in reverse registration order
 *
 * @return  ESP_OK, or ESP_FAIL if any stop failed (all are still attempted)
 */
esp_err_t app_service_stop_all(void);

/**
 * @brief  Find a registered service by name
 *
 * @return  Descriptor pointer, or NULL if not found
 */
const app_service_t *app_service_find(const char *name);

#ifdef __cplusplus
}
#endif
