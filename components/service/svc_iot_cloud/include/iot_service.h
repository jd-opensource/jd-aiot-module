/*
 * iot_service.h — IoT control cloud service (xiot / xcp_client).
 * Owns object-model properties/events, OTA handling, timers and downloads.
 * Reacts to APP_EVT_CLOUD_CONNECT, reports APP_EVT_IOT_CLOUD_*.
 */

#pragma once

#include "app_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Get this service's lifecycle descriptor for registration
 *
 * @return Non-NULL pointer to a static descriptor
 */
const app_service_t *iot_service(void);

#ifdef __cplusplus
}
#endif
