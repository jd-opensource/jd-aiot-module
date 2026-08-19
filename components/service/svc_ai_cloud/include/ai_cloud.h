/*
 * ai_cloud.h — AI dialog cloud service (WebSocket).
 * HMAC auth, WebSocket session state machine (ASR/TTS/interrupt/audiobook),
 * opus up/downlink. Reacts to APP_EVT_CLOUD_CONNECT, reports APP_EVT_AI_CLOUD_*.
 */

#pragma once

#include <stdbool.h>

#include "app_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Get this service's lifecycle descriptor for registration
 *
 * @return Non-NULL pointer to a static descriptor
 */
const app_service_t *ai_cloud_service(void);

/**
 * @brief  Report whether AI cloud connection setup is still in progress
 *
 * @return true during auth, client start, or WebSocket handshake
 */
bool ai_cloud_is_connecting(void);

#ifdef __cplusplus
}
#endif
