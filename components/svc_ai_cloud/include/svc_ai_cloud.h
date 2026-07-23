/*
 * svc_ai_cloud.h — AI dialog cloud service (WebSocket).
 *
 * Owns the AI conversation link: HMAC auth (getToken -> register/botid), the
 * WebSocket session state machine (ASR/TTS/interrupt/audiobook), opus audio
 * up/downlink, and the record uplink fed by drv_us673. Reacts to
 * APP_EVT_CLOUD_CONNECT and reports state via APP_EVT_AI_CLOUD_*.
 *
 * NOTE: this is currently a skeleton that wires the service into the boot
 * spine; the auth/WS/session body is ported in a later work order (see the
 * B-layer breakdown in the handoff).
 */

#pragma once

#include "app_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Get this service's lifecycle descriptor for registration
 *
 * @return Non-NULL pointer to a static descriptor
 */
const app_service_t *svc_ai_cloud_service(void);

#ifdef __cplusplus
}
#endif
