/* 启动框架：初始化核心设施、启动已注册服务并进入事件循环。 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

esp_err_t app_runtime_init(void);

void app_runtime_run(void);

#ifdef __cplusplus
}
#endif
