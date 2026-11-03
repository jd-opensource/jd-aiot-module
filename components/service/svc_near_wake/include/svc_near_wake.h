/* 近场唤醒仲裁服务：比较 UDP 与 BLE 通道后决定本机是否响应。 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "app_service.h"

#ifdef __cplusplus
extern "C"
{
#endif

const app_service_t *svc_near_wake_service(void);

esp_err_t svc_near_wake_set_voice_enabled(bool enabled);

bool svc_near_wake_is_voice_enabled(void);

esp_err_t svc_near_wake_set_nearby_enabled(bool enabled);

bool svc_near_wake_is_nearby_enabled(void);

esp_err_t svc_near_wake_set_rms_params(uint8_t type, int32_t param1,
                                       int32_t param2, int32_t param3);

#ifdef __cplusplus
}
#endif
