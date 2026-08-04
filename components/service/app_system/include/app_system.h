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

/**
 * @brief  Register the pre-reset teardown hook (DI seam)
 *
 * @note   Factory reset must stop the cloud/audiobook producers BEFORE the
 *         reset.mp3 prompt takes the US673 play channel, or the still-alive
 *         book download keeps writing MP3 into the shared ring and collides
 *         with the prompt over the play channel (US673 0x020d storm). The
 *         event bus is async/serial on one dispatch task, and app_system's
 *         own reset handler runs first and blocks until esp_restart(), so a
 *         reset-event subscriber in svc_ai_cloud would never be reached —
 *         hence this synchronous DI seam instead (same pattern as
 *         set_dialogue_handler / set_factory_ops). The owner (svc_ai_cloud)
 *         registers a teardown that stops the book, ends the session, and
 *         disconnects the WebSocket. Safe to call with NULL (no-op) if no
 *         cloud service is wired.
 *
 * @param[in]  teardown  Function called synchronously from the reset handler
 *                       before the reset prompt plays; NULL clears any prior hook
 */
void app_system_set_reset_teardown(void (*teardown)(void));

/**
 * @brief  Register the pre-reset module notify hook (DI seam)
 *
 * @note   Factory reset must tell the AT peer before provisioning keys are cleared
 *         and reset.mp3 plays. svc_at_uart owns the AT command id and registers the
 *         notify callback here; app_system only owns reset ordering.
 *
 * @param[in]  notify  Function called synchronously before reset teardown; NULL clears it
 */
void app_system_set_reset_notify(void (*notify)(void));

#ifdef __cplusplus
}
#endif
