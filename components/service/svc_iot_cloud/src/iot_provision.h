/*
 * iot_provision.h — xiot device certificate activation.
 *
 * Turns the one-shot cert_token (saved at BLE provisioning) into a long-lived
 * device certificate: fetches the public config (access-point + cert-obtain
 * URLs) then the device certificate/private key, persisting them to NVS.
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Ensure the xiot device certificate/private key/access-point URL exist.
 *
 * If already provisioned (all three in NVS) returns immediately. Otherwise runs
 * the blocking activation chain (public config -> device cert) using the stored
 * config URL and cert_token, then deletes the consumed cert_token. Must be called
 * from a task (blocking HTTPS), never an event callback.
 *
 * @return ESP_OK if certificate material is present after the call
 */
esp_err_t iot_provision_ensure_cert(void);

#ifdef __cplusplus
}
#endif
