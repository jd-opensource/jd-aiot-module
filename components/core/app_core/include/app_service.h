/*
 * app_service.h — 提供统一 init/start/stop/deinit 生命周期的服务注册表；
 * 注册顺序即初始化和启动顺序。
 *
 * 生命周期状态：init/start 已由 app_runtime_run 完整接入。stop/deinit
 * 仅为低功耗预留接口——stop_all 当前无调用方，reset/sleep 会在
 * app_system 中直接调用 esp_restart()/esp_deep_sleep_start()，
 * 因此不能依赖断电前执行这些阶段。
 */

#pragma once

#include "esp_err.h"
#include "joyinside_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 服务生命周期描述符；为 NULL 的阶段会被跳过
 */
typedef struct app_service
{
    const char *name;                    /*!< 稳定的服务名称，不复制字符串 */
    esp_err_t (*init)(void *ctx);        /*!< 分配资源、订阅事件并创建任务 */
    esp_err_t (*start)(void *ctx);       /*!< 开始运行 */
    esp_err_t (*stop)(void *ctx);        /*!< 停止运行，供低功耗流程使用 */
    esp_err_t (*deinit)(void *ctx);      /*!< 释放 init 获取的全部资源 */
    void       *ctx;                     /*!< 服务所有的上下文句柄 */
} app_service_t;

/**
 * @brief 注册服务；浅拷贝描述符，顺序决定初始化和启动顺序
 *
 * @param[in] svc 待注册的服务描述符
 * @return ESP_OK、ESP_ERR_INVALID_ARG 或 JOYINSIDE_ERR_REGISTRY_FULL
 */
esp_err_t app_service_register(const app_service_t *svc);

/**
 * @brief 按注册顺序调用所有服务的 init()
 *
 * @return 全部成功时返回 ESP_OK；任一失败时返回 ESP_FAIL，仍尝试其余服务且不回滚
 */
esp_err_t app_service_init_all(void);

/**
 * @brief 按注册顺序调用所有服务的 start()
 *
 * @return 全部成功时返回 ESP_OK；任一失败时返回 ESP_FAIL，仍尝试其余服务且不回滚
 */
esp_err_t app_service_start_all(void);

/**
 * @brief 按注册逆序调用所有服务的 stop()
 *
 * @return 全部成功时返回 ESP_OK；任一失败时返回 ESP_FAIL，仍尝试其余服务且不回滚
 */
esp_err_t app_service_stop_all(void);

/**
 * @brief 按名称查找已注册服务
 *
 * @param[in] name 待查找的服务名称
 * @return 描述符指针；未找到时返回 NULL
 */
const app_service_t *app_service_find(const char *name);

#ifdef __cplusplus
}
#endif
