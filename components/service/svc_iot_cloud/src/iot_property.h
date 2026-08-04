/*
 * iot_property.h — xiot object-model property reporting.
 * Builds and sends the device's module properties (firmware/hardware info,
 * Wi-Fi connectivity, speaker) as an xiot property-notify.
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Report this device's module properties to the xiot cloud.
 * @note  Runs on the xcp_client worker thread (connect callback). No-op if the
 *        client or DID is unavailable.
 * @param[in] client The xcp_client handle
 */
void iot_property_module_notify(void *client);

#ifdef __cplusplus
}
#endif
