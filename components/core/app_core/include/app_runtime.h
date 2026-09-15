/*
 * app_runtime.h — 启动框架核心。
 *
 * app_main 为开发板上电并注册服务后，将控制权交至此处：
 * app_runtime_init() 建立核心基础设施（内存、事件总线、KV、定时器）；
 * app_runtime_run() 初始化并启动所有已注册服务，然后进入事件循环。
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 初始化核心框架基础设施
 *
 * @note 顺序：安装 cJSON/PSRAM 内存钩子 → 初始化 KV（内部初始化 NVS）
 *       → 初始化事件总线 → 初始化软件定时器。仅调用一次，并在注册服务前调用。
 * @return ESP_OK 成功，否则返回对应基础设施的初始化错误码
 */
esp_err_t app_runtime_init(void);

/**
 * @brief 初始化并启动所有已注册服务，然后运行事件循环
 *
 * @note 不返回；调用方任务将成为事件派发任务。调用前须注册所有服务。
 * @return 无返回值
 */
void app_runtime_run(void);

#ifdef __cplusplus
}
#endif
