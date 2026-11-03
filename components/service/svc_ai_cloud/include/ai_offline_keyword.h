/* 离线命令词：按唤醒时的在线或离线状态打开本地识别窗口。 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

esp_err_t ai_offline_keyword_init(void);

void ai_offline_keyword_on_wake(bool offline);

#ifdef __cplusplus
}
#endif
