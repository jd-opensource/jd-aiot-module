/*
 * AI cloud authentication: botid provisioning chain (signature -> getToken ->
 * register), persisted to NVS. BLOCKING HTTPS — call from a service task.
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Ensure a botid is present in NVS, fetching it if absent
 *
 * @note   No-op if already stored; otherwise runs the provisioning chain.
 *
 * @return ESP_OK, ESP_ERR_INVALID_STATE (not provisioned), or ESP_FAIL
 */
esp_err_t ai_auth_ensure_botid(void);

#ifdef __cplusplus
}
#endif
