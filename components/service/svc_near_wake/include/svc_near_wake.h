/*
 * svc_near_wake.h — nearest-wake arbitration service.
 *
 * Gates the US673 wake event through the v1.6.0-compatible proximity
 * arbitration (UDP multicast + BLE adv/scan). The winner re-posts
 * APP_EVT_NEAR_WAKE_WIN, which ai_cloud consumes exactly like the old wake
 * event; losers stay silent. Enabled at compile time via Kconfig
 * NEAR_WAKE_ENABLE_DEFAULT (no runtime switch).
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "app_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Get this service's lifecycle descriptor for registration
 */
const app_service_t *svc_near_wake_service(void);

esp_err_t svc_near_wake_set_rms_params(uint8_t type, int32_t param1,
                                       int32_t param2, int32_t param3);

#ifdef __cplusplus
}
#endif
