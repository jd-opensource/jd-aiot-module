/*
 * svc_audio.h — audio service: owns the US673 driver and prompt playback.
 *
 * Bridges the US673 driver to the event bus: turns wake reports into
 * APP_EVT_WAKEUP, and plays local prompts in response to spine events.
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
