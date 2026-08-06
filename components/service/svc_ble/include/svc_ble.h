/*
 * svc_ble.h — BLE provisioning service.
 * On APP_EVT_BLE_START brings up the NimBLE peripheral, advertises
 * "JD.IoT.<mac>", persists received Wi-Fi credentials to NVS and re-runs the
 * provisioning check so the device associates.
 */

#pragma once

#include <stdbool.h>

#include "app_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Get this service's lifecycle descriptor for registration
 */
const app_service_t *svc_ble_service(void);

/**
 * @brief  Whether BLE provisioning is currently running (advertising)
 *
 * @note   True from APP_EVT_BLE_START until APP_EVT_BLE_STOP (success,
 *         timeout or explicit stop). Consumers that share the NimBLE host
 *         (e.g. near-wake BLE arbitration) must not grab the adv/scan channel
 *         while provisioning owns it.
 */
bool svc_ble_is_provisioning(void);

#ifdef __cplusplus
}
#endif
