/*
 * iot_property.h — xiot object-model property reporting.
 *
 * Builds and sends the device's module properties (firmware/hardware info,
 * Wi-Fi connectivity, speaker) as an xiot property-notify. Timer properties
 * are reported once the batch-4 device_timer port lands.
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Report this device's module properties to the xiot cloud.
 *
 * @note   Runs on the xcp_client worker thread (called from the connect
 *         callback). Sends via the given client; no-op if client is NULL or the
 *         DID is unavailable.
 *
 * @param[in]  client  The xcp_client handle
 */
void iot_property_module_notify(void *client);

#ifdef __cplusplus
}
#endif
