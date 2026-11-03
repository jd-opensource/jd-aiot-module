/* 统一任务创建入口，栈、优先级、核心和 caps 集中在 app_task_prio.h。 */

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
    const char     *name;        /*!< 任务名称，用于调试器和日志 */
    TaskFunction_t  fn;          /*!< 任务入口函数 */
    uint32_t        stack_bytes; /*!< 栈大小，单位为字节 */
    UBaseType_t     priority;    /*!< FreeRTOS 优先级 */
    BaseType_t      core_id;     /*!< 0、1 或 tskNO_AFFINITY */
    uint32_t        caps;        /*!< 0 表示默认堆；否则为栈和 TCB 使用的 MALLOC_CAP_* */
} app_task_spec_t;

esp_err_t app_task_create(const app_task_spec_t *spec, void *arg, TaskHandle_t *out_handle);

#ifdef __cplusplus
}
#endif
