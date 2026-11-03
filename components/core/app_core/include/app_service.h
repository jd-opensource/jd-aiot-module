/* 服务注册表：注册顺序即初始化和启动顺序；stop/deinit 目前没有调用方。 */

#pragma once

#include "esp_err.h"
#include "joyinside_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 服务描述符；为 NULL 的阶段会被跳过
 */
typedef struct app_service
{
    const char *name;               /*!< 稳定的服务名称，不复制字符串 */
    esp_err_t (*init)(void *ctx);   /*!< 分配资源、订阅事件并创建任务 */
    esp_err_t (*start)(void *ctx);  /*!< 开始运行 */
    esp_err_t (*stop)(void *ctx);   /*!< 停止运行，供低功耗流程使用 */
    esp_err_t (*deinit)(void *ctx); /*!< 释放 init 获取的全部资源 */
    void       *ctx;                /*!< 服务所有的上下文句柄 */
} app_service_t;

esp_err_t app_service_register(const app_service_t *svc);

esp_err_t app_service_init_all(void);

esp_err_t app_service_start_all(void);

esp_err_t app_service_stop_all(void);

const app_service_t *app_service_find(const char *name);

#ifdef __cplusplus
}
#endif
