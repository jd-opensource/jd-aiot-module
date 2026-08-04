/*
 * app_service.h — service registry and uniform lifecycle.
 *
 * Each domain (wifi, dev_info, us673, clouds, book, ota, ble) is a service
 * with a uniform init/start/stop/deinit lifecycle. The registry lets the app
 * bring services up without hardcoding a call list, and gives low-power code a
 * uniform stop/deinit hook per service.
 *
 * LIFECYCLE STATUS (read before relying on stop/deinit):
 *   init/start are fully wired: app_runtime_run() calls init_all then
 *   start_all in registration order, and every service implements them.
 *   stop/deinit are a LOW-POWER PREVIEW, not a live path: app_service_stop_all()
 *   has no caller in this tree, most services leave stop/deinit NULL, and
 *   there is no deinit_all loop. Reset/sleep deliberately bypass the registry —
 *   app_system's handlers go straight to esp_restart()/esp_deep_sleep_start()
 *   (the event bus is async, so waiting for stop_all before power-off would
 *   introduce ordering hazards). Do not assume stop/deinit run before
 *   power-off until a real graceful-shutdown caller exists (e.g. stop services
 *   before an OTA reboot).
 */

#pragma once

#include "esp_err.h"
#include "joyinside_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Service lifecycle descriptor
 *
 *         A service supplies whichever phases it needs; NULL phases are
 *         skipped. ctx is passed to every phase and is owned by the service.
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
 * @brief  Register a service
 *
 * @note   The descriptor is copied into the registry; the caller's struct need
 *         not persist. Registration order is the init/start order.
 *
 * @param[in]  svc  Descriptor; must be non-NULL with a non-NULL name
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   If svc or svc->name is NULL
 *       - JOYINSIDE_ERR_REGISTRY_FULL If the registry is full
 */
esp_err_t app_service_register(const app_service_t *svc);

/**
 * @brief  Call init() on every registered service, in registration order
 *
 * @return
 *       - ESP_OK    If all services initialised
 *       - ESP_FAIL  If any service's init returned an error (all are still attempted)
 */
esp_err_t app_service_init_all(void);

/**
 * @brief  Call start() on every registered service, in registration order
 *
 * @return
 *       - ESP_OK    If all services started
 *       - ESP_FAIL  If any service's start returned an error (all are still attempted)
 */
esp_err_t app_service_start_all(void);

/**
 * @brief  Call stop() on every registered service, in reverse registration order
 *
 * @return
 *       - ESP_OK    If all services stopped
 *       - ESP_FAIL  If any service's stop returned an error (all are still attempted)
 */
esp_err_t app_service_stop_all(void);

/**
 * @brief  Find a registered service by name
 *
 * @param[in]  name  Service name to look up
 *
 * @return Pointer to the registered descriptor, or NULL if not found
 */
const app_service_t *app_service_find(const char *name);

#ifdef __cplusplus
}
#endif
