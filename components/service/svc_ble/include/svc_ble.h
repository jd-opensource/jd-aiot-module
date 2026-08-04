/*
 * svc_ble.h — BLE provisioning service.
 * On APP_EVT_BLE_START brings up the NimBLE peripheral, advertises
 * "JD.IoT.<mac>", persists received Wi-Fi credentials to NVS and re-runs the
 * provisioning check so the device associates.
 */

#pragma once

#include "app_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Get this service's lifecycle descriptor for registration
 */
const app_service_t *svc_ble_service(void);

#ifdef __cplusplus
}
#endif
