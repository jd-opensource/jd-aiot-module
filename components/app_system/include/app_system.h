/*
 * app_system.h — system state machine + boot orchestration service.
 *
 * Owns the device's top-level state and sequences the boot spine by reacting
 * to events on the bus. Other services report progress by posting events; this
 * service reacts and advances the state, so no service calls another directly.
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

#ifdef __cplusplus
}
#endif
