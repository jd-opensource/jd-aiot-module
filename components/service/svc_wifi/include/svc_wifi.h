/*
 * svc_wifi.h — Wi-Fi 服务。
 * 封装 wifi_manager，并将其回调转换为事件总线事件：
 * 收到 APP_EVT_WIFI_CONNECT_START 时连接，获取 IP 后投递 APP_EVT_NET_READY。
 */

#pragma once

#include "app_service.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 获取用于注册的 Wi-Fi 服务生命周期描述符。
 *
 * @return Wi-Fi 服务生命周期描述符的只读地址。
 */
const app_service_t *svc_wifi_service(void);

#ifdef __cplusplus
}
#endif
