/*
 * svc_iot_cloud.h — IoT control cloud service (xiot / xcp_client).
 *
 * Owns the IoT control link: the object-model properties/events, OTA message
 * handling, timers, and resource downloads over xcp_client. Reacts to
 * APP_EVT_CLOUD_CONNECT and reports state via APP_EVT_IOT_CLOUD_*.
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
const app_service_t *svc_iot_cloud_service(void);

#ifdef __cplusplus
}
#endif
