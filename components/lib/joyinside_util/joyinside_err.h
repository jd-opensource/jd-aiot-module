/*
 * joyinside_err.h — JoyInside-specific esp_err_t values.
 *
 * Use esp_err_t as the single status type. Prefer ESP_ERR_* when ESP-IDF
 * already expresses the condition; reserve JOYINSIDE_ERR_* for JoyInside
 * domain errors that do not have a standard ESP-IDF equivalent.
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
