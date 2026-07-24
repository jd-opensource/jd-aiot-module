/*
 * svc_ble.h — BLE provisioning service.
 *
 * Drives the JD.IoT BLE provisioning flow: on APP_EVT_BLE_START it brings up
 * the NimBLE peripheral (owned by the self-contained nimble_app component) and
 * advertises as "JD.IoT.<mac>"; the provisioning callback persists the received
 * Wi-Fi credentials to NVS and re-triggers the provisioning check so the device
 * proceeds to associate. Cross-domain effects (credential storage, prompt tone)
 * are wired through the event bus / typed KV accessors, not direct coupling.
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
