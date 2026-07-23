/*
 * ai_auth.h — AI cloud authentication (svc_ai_cloud internal).
 *
 * Runs the botid provisioning chain: HMAC-MD5 signature -> POST /auth/getToken
 * -> POST /device/register, persisting the returned botid to NVS. This is the
 * prerequisite for opening the AI dialog WebSocket.
 *
 * BLOCKING: performs synchronous HTTPS requests; call from a service task, not
 * from an event-bus handler.
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Ensure a botid is present in NVS, fetching it if absent
 *
 * @note   No-op (returns ESP_OK) when a botid is already stored. Otherwise
 *         reads the identity keys (accessKeyID/secret, vendorId, DID) and runs
 *         the signature -> getToken -> register chain, retrying on failure.
 *
 * @return
 *       - ESP_OK                 A botid is present (already stored or freshly fetched)
 *       - ESP_ERR_INVALID_STATE  Missing identity keys (device not provisioned)
 *       - ESP_FAIL               The chain ran but no botid was obtained
 */
esp_err_t ai_auth_ensure_botid(void);

#ifdef __cplusplus
}
#endif
