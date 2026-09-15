/*
 * app_system.h — 系统状态机与启动编排服务。
 * 通过事件总线串联启动流程，服务之间不直接调用。
 */

#pragma once

#include "app_service.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 设备主状态。
 */
typedef enum
{
    APP_SYS_WAIT_UART_INFO = 0,   /*!< 等待串口下发设备信息 */
    APP_SYS_NOT_CONFIG,           /*!< 设备未配网，需要蓝牙配网 */
    APP_SYS_CONFIGED_NOT_WIFI,    /*!< 已配网，Wi-Fi 尚未连接 */
    APP_SYS_WIFI_READY,           /*!< Wi-Fi 已连接并获取 IP */
    APP_SYS_CLOUD_NOT_CONNECTED,  /*!< Wi-Fi 已连接，云服务未连接 */
    APP_SYS_CLOUD_CONNECTED,      /*!< 云服务已连接 */
    APP_SYS_UNKNOWN = 0xFF,       /*!< 初始或未知状态 */
} app_sys_state_t;

/**
 * @brief 获取系统服务生命周期描述符。
 *
 * @return 用于 app_service_register() 注册的静态描述符。
 */
const app_service_t *app_system_service(void);

/**
 * @brief 获取当前设备主状态。
 *
 * @return 当前设备主状态。
 */
app_sys_state_t app_system_get_state(void);

/**
 * @brief 注册复位前的业务收尾回调。
 *
 * @note 复位处理器在播放提示音前同步调用；事件总线串行分发，订阅者执行时机过晚。
 *
 * @param[in] teardown 收尾回调，NULL 表示清除。
 *
 * @return 无。
 */
void app_system_set_reset_teardown(void (*teardown)(void));

/**
 * @brief 注册复位前的对端通知回调。
 *
 * @note reset.mp3 播放等待结束后、ESP32 重启前通知 AT 对端。
 *
 * @param[in] notify 同步通知回调，NULL 表示清除。
 *
 * @return 无。
 */
void app_system_set_reset_notify(void (*notify)(void));

#ifdef __cplusplus
}
#endif
