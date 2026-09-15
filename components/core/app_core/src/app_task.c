#include "app_task.h"

#include "freertos/idf_additions.h"

#include "joyinside_log.h"

static const char *TAG = "app_task"; /* 日志模块标签。 */

/**
 * @brief 按任务规格创建 FreeRTOS 任务。
 * @param[in] spec 任务创建规格。
 * @param[in] arg 传给任务入口函数的参数。
 * @param[out] out_handle 接收任务句柄的地址。
 * @return 成功返回 ESP_OK，否则返回参数或内存错误。
 */
esp_err_t app_task_create(const app_task_spec_t *spec, void *arg, TaskHandle_t *out_handle)
{
    /* 规格、任务入口或任务名称为空时无法创建任务。 */
    if (spec == NULL || spec->fn == NULL || spec->name == NULL)
    {
        joyinside_log_err(TAG, "Create failed: spec, fn or name is NULL");
        return ESP_ERR_INVALID_ARG;
    }

    BaseType_t ok; /* FreeRTOS 任务创建结果。 */

    /* 指定内存能力时使用带 caps 的任务创建接口。 */
    if (spec->caps != 0)
    {
        ok = xTaskCreatePinnedToCoreWithCaps(spec->fn, spec->name, spec->stack_bytes, arg,
                                             spec->priority, out_handle, spec->core_id, spec->caps);
    }
    /* 未指定内存能力时使用默认任务创建接口。 */
    else
    {
        ok = xTaskCreatePinnedToCore(spec->fn, spec->name, spec->stack_bytes, arg,
                                     spec->priority, out_handle, spec->core_id);
    }

    /* FreeRTOS 未成功创建任务时报告内存不足。 */
    if (ok != pdPASS)
    {
        joyinside_log_err(TAG, "Create '%s' failed: out of memory (stack %u)",
                          spec->name, (unsigned)spec->stack_bytes);
        return ESP_ERR_NO_MEM;
    }

    joyinside_log_info(TAG, "Create '%s': prio %u core %d stack %u",
                       spec->name, (unsigned)spec->priority, (int)spec->core_id, (unsigned)spec->stack_bytes);
    return ESP_OK;
}
