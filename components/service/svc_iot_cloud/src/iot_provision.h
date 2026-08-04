/*
 * iot_provision.h — xiot device certificate activation.
 * Turns the one-shot cert_token into a long-lived device certificate: fetch
 * the public config, then the device cert/private key, and persist to NVS.
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Ensure the xiot device certificate/private key/access-point URL exist.
 * @note  If unprovisioned, runs the blocking activation chain (public config ->
 *        device cert), then deletes the consumed cert_token. Call from a task
 *        (blocking HTTPS), never an event callback.
 * @return ESP_OK if certificate material is present after the call
 */
esp_err_t iot_provision_ensure_cert(void);

#ifdef __cplusplus
}
#endif
