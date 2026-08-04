/*
 * iot_cloud.h — xiot control-link lifecycle over xcp_client.
 * Reads cert/key/url from NVS, builds the connect URL, and starts the xcp_client,
 * which owns its own worker thread and reconnect loop for the life of the boot.
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Bring up the xiot control link (idempotent).
 * @note  Call from a task, not an event callback. Second call is a no-op.
 * @return ESP_OK, ESP_ERR_NOT_FOUND (unprovisioned), ESP_ERR_NO_MEM, ESP_FAIL.
 */
esp_err_t iot_cloud_start(void);

/**
 * @brief Whether the xcp_client has been created and started this boot.
 * @note  Reflects client existence, not link up/down state.
 */
bool iot_cloud_is_started(void);

/**
 * @brief The live xcp_client handle, or NULL before it is started.
 * @note  Valid from a successful iot_cloud_start() to end of boot.
 */
void *iot_cloud_get_client(void);

/**
 * @brief Current control-link up/down state.
 * @note  Distinct from iot_cloud_is_started(); updated via iot_cloud_set_connected().
 */
bool iot_cloud_is_connected(void);

/**
 * @brief  Record the control-link up/down state.
 *
 * @param[in]  connected  Non-zero when the xcp link is up
 */
void iot_cloud_set_connected(bool connected);

#ifdef __cplusplus
}
#endif
