/*
 * app_err.h — application-wide error space.
 *
 * New code uses esp_err_t as the single status type. A small custom range is
 * reserved here for conditions the standard ESP_ERR_* set does not express.
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define APP_ERR_BASE           0xA000                 /*!< Base of the application error space */
#define APP_ERR_NOT_READY      (APP_ERR_BASE + 0x01)  /*!< Dependency/service not ready yet */
#define APP_ERR_REGISTRY_FULL  (APP_ERR_BASE + 0x02)  /*!< A fixed-capacity registry is full */
#define APP_ERR_ALREADY        (APP_ERR_BASE + 0x03)  /*!< Resource already registered/initialised */

#ifdef __cplusplus
}
#endif
