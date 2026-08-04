/*
 * svc_audio.h — audio service: owns the US673 driver and prompt playback.
 * Bridges US673 to the event bus: wake reports -> APP_EVT_WAKEUP, prompt playback.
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
const app_service_t *svc_audio_service(void);

#ifdef __cplusplus
}
#endif
