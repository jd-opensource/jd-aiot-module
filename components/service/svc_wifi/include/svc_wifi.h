/*
 * svc_wifi.h — Wi-Fi service.
 * Wraps wifi_manager; bridges its callback to the event bus:
 * connects on APP_EVT_WIFI_CONNECT_START, posts APP_EVT_NET_READY on GOT_IP.
 */

#pragma once

#include "app_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Get this service's lifecycle descriptor for registration
 */
const app_service_t *svc_wifi_service(void);

#ifdef __cplusplus
}
#endif
