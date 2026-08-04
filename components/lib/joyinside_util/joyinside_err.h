/*
 * joyinside_err.h — JoyInside-specific esp_err_t values.
 * Use ESP_ERR_* where IDF covers the condition; JOYINSIDE_ERR_* otherwise.
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define JOYINSIDE_ERR_BASE           0xA000
#define JOYINSIDE_ERR_NOT_READY      (JOYINSIDE_ERR_BASE + 0x01)
#define JOYINSIDE_ERR_REGISTRY_FULL  (JOYINSIDE_ERR_BASE + 0x02)
#define JOYINSIDE_ERR_ALREADY        (JOYINSIDE_ERR_BASE + 0x03)

#ifdef __cplusplus
}
#endif
