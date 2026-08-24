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
 * @brief 设备主状态
 */
typedef enum {
    APP_SYS_WAIT_UART_INFO = 0,   /*!< 等待串口下发设备信息 */
    APP_SYS_NOT_CONFIG,           /*!< 设备未配网，需要蓝牙配网 */
    APP_SYS_CONFIGED_NOT_WIFI,    /*!< 已配网，Wi-Fi 尚未连接 */
    APP_SYS_WIFI_READY,           /*!< Wi-Fi 已连接并获取 IP */
    APP_SYS_CLOUD_NOT_CONNECTED,  /*!< Wi-Fi 已连接，云服务未连接 */
    APP_SYS_CLOUD_CONNECTED,      /*!< 云服务已连接 */
    APP_SYS_UNKNOWN = 0xFF,       /*!< 初始或未知状态 */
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
 * @note   reset.mp3 播放等待结束后、ESP32 重启前通知 AT 对端
 * @param[in]  notify  同步通知回调；NULL 表示清除
 */
void app_system_set_reset_notify(void (*notify)(void));

#ifdef __cplusplus
}
#endif
