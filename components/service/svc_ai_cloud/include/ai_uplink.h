/* Opus 上行发送任务：取编码帧，连接且会话就绪时发往云端。 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

    esp_err_t ai_uplink_init(void);

#ifdef __cplusplus
}
#endif
