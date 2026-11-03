/* AI 对话云服务（WebSocket）：鉴权、会话流程和 Opus 上下行。 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "app_service.h"

#ifdef __cplusplus
extern "C"
{
#endif

    const app_service_t *ai_cloud_service(void);

    esp_err_t ai_cloud_set_suspended(bool suspended);

    esp_err_t ai_cloud_write_silence_seconds_to_flash(uint16_t seconds);

    uint16_t ai_cloud_get_silence_seconds(void);

    esp_err_t ai_cloud_speak_text(const char *text);

#ifdef __cplusplus
}
#endif
