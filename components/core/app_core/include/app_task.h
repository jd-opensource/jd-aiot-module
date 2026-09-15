/*
 * app_task.h — 统一任务工厂，使栈、优先级、核心和 caps 在同一处声明
 * （命名值见 app_task_prio.h）。
 */

#pragma once

#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 任务创建规格，优先使用 app_task_prio.h 常量而非字面量
 */
typedef struct
{
    const char     *name;         /*!< 任务名称，用于调试器和日志 */
    TaskFunction_t  fn;           /*!< 任务入口函数 */
    uint32_t        stack_bytes;  /*!< 栈大小，单位为字节 */
    UBaseType_t     priority;     /*!< FreeRTOS 优先级 */
    BaseType_t      core_id;      /*!< 0、1 或 tskNO_AFFINITY */
    uint32_t        caps;         /*!< 0 表示默认堆；否则为栈和 TCB 使用的 MALLOC_CAP_* */
} app_task_spec_t;

/**
 * @brief 按规格创建任务
 *
 * @param[in] spec 任务创建规格
 * @param[in] arg 传给任务入口函数的参数
 * @param[out] out_handle 接收任务句柄的地址；可按 FreeRTOS 接口约定传 NULL
 * @note caps != 0 时创建带 caps 的栈；此类任务必须用
 *       vTaskDeleteWithCaps() 自行删除。
 * @return ESP_OK、ESP_ERR_INVALID_ARG 或 ESP_ERR_NO_MEM
 */
esp_err_t app_task_create(const app_task_spec_t *spec, void *arg, TaskHandle_t *out_handle);

#ifdef __cplusplus
}
#endif
