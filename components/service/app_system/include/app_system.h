/*
 * app_system.h — system state machine + boot orchestration service.
 * Reacts to bus events to sequence the boot spine; services never call each other.
 */

#pragma once

#include "app_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Top-level device state
 */
typedef enum {
    APP_SYS_WAIT_UART_INFO = 0,   /*!< Waiting for provisioning info over UART */
    APP_SYS_NOT_CONFIG,           /*!< Not provisioned (needs BLE config) */
    APP_SYS_CONFIGED_NOT_WIFI,    /*!< Provisioned, Wi-Fi not yet connected */
    APP_SYS_WIFI_READY,           /*!< Wi-Fi connected (has IP) */
    APP_SYS_CLOUD_NOT_CONNECTED,  /*!< Wi-Fi up, cloud not connected */
    APP_SYS_CLOUD_CONNECTED,      /*!< Cloud connected */
    APP_SYS_UNKNOWN = 0xFF,       /*!< Initial/unknown */
} app_sys_state_t;

/**
 * @brief  Get this service's lifecycle descriptor for registration
 *
 * @return Non-NULL pointer to a static descriptor; register with app_service_register()
 */
const app_service_t *app_system_service(void);

/**
 * @brief  Read the current top-level device state
 *
 * @return The current app_sys_state_t value
 */
app_sys_state_t app_system_get_state(void);

/**
 * @brief  Register the pre-reset teardown hook (DI seam)
 * @note   Synchronous, from the reset handler before the prompt: the bus is
 *         serial on one dispatch task, so a subscriber would run too late.
 * @param[in]  teardown  Called before the reset prompt plays; NULL clears the hook
 */
void app_system_set_reset_teardown(void (*teardown)(void));

/**
 * @brief  Register the pre-reset module notify hook (DI seam)
 * @note   Tells the AT peer before keys are cleared and reset.mp3 plays;
 *         svc_at_uart owns the AT id and registers here.
 * @param[in]  notify  Called synchronously before reset teardown; NULL clears it
 */
void app_system_set_reset_notify(void (*notify)(void));

#ifdef __cplusplus
}
#endif
