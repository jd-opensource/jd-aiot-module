#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief 初始化离线关键词状态、事件订阅及工作任务。 */
esp_err_t ai_offline_keyword_init(void);

/** @brief 按离线状态打开或关闭本地识别窗口。 */
void ai_offline_keyword_on_wake(bool offline);

#ifdef __cplusplus
}
#endif
