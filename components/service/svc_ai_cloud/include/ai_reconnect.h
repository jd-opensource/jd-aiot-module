/* 断线自动重连：指数退避调度，主动关闭期间不重连。 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

esp_err_t ai_reconnect_init(void);

void ai_reconnect_suppress(bool suppress);

bool ai_reconnect_is_pending(void);

#ifdef __cplusplus
}
#endif
