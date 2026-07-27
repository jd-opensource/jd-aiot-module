/*
 * iot_cloud.h — xiot control-link lifecycle over xcp_client.
 *
 * Reads the activated device certificate/private key/access-point URL from NVS,
 * builds the connect URL (base/did/pid/feature) and brings up the xcp_client.
 * The xcp_client owns its own worker thread and reconnect loop, so the link is
 * created once per boot and stays alive; link-state changes surface as
 * APP_EVT_IOT_CLOUD_* events from iot_msg's connect callback.
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Bring up the xiot control link (idempotent).
 *
 * Reads the device certificate material + identity from NVS, creates and starts
 * the xcp_client, and registers the message/connect callbacks. Must be called
 * from a task, never an event callback: it reads NVS and creates the client.
 * A second call while already started is a no-op.
 *
 * @return
 *       - ESP_OK             Client created and started (or already started)
 *       - ESP_ERR_NOT_FOUND  Device not provisioned (missing cert/key/url/did)
 *       - ESP_ERR_NO_MEM     Buffer or client allocation failed
 *       - ESP_FAIL           xcp_client start failed
 */
esp_err_t iot_cloud_start(void);

/**
 * @brief  Whether the xcp_client has been created and started this boot.
 *
 * @note   Reflects "client exists and is running its own reconnect loop", not
 *         the current link up/down state. Used to debounce repeated connect
 *         requests on the shared APP_EVT_CLOUD_CONNECT topic.
 */
bool iot_cloud_is_started(void);

/**
 * @brief  The live xcp_client handle, or NULL before it is started.
 *
 * @note   Used by iot_spec to send object-model results/reports. The handle is
 *         valid from a successful iot_cloud_start() to end of boot.
 */
void *iot_cloud_get_client(void);

/**
 * @brief  Current control-link up/down state.
 *
 * @note   Distinct from iot_cloud_is_started(): the client can be started (and
 *         self-reconnecting) while the link is momentarily down. Updated from
 *         iot_msg's connect callback via iot_cloud_set_connected().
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
