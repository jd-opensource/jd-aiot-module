/*
 * app_task.h — task factory: one entry point so stack/priority/core/caps are
 * always stated together (named values in app_task_prio.h).
 */

#pragma once

#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Task creation spec (prefer app_task_prio.h constants over literals)
 */
typedef struct {
    const char     *name;         /*!< Task name (for debugger / logs) */
    TaskFunction_t  fn;           /*!< Task entry function */
    uint32_t        stack_bytes;  /*!< Stack size in bytes */
    UBaseType_t     priority;     /*!< FreeRTOS priority */
    BaseType_t      core_id;      /*!< 0, 1, or tskNO_AFFINITY */
    uint32_t        caps;         /*!< 0 for default heap; else MALLOC_CAP_* for stack+TCB */
} app_task_spec_t;

/**
 * @brief  Create a task from a spec
 *
 * @note   caps != 0 creates a caps-tagged stack; such tasks must delete
 *         themselves with vTaskDeleteWithCaps().
 *
 * @return  ESP_OK, ESP_ERR_INVALID_ARG, or ESP_ERR_NO_MEM
 */
esp_err_t app_task_create(const app_task_spec_t *spec, void *arg, TaskHandle_t *out_handle);

#ifdef __cplusplus
}
#endif
