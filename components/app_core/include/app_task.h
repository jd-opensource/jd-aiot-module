/*
 * app_task.h — task factory.
 *
 * All tasks are created through one entry point from an explicit spec, so
 * stack/priority/core/caps are always stated together. Named values for the
 * product's tasks live in app_task_prio.h.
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
 * @brief  Task creation spec
 *
 *         Fully describes one task. Prefer the named constants in
 *         app_task_prio.h for priority/core/stack rather than literals.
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
 * @note   When spec->caps is non-zero the task is created with a caps-tagged
 *         stack; such a task MUST delete itself with vTaskDeleteWithCaps().
 *         When caps is 0 the task uses the default heap and deletes with
 *         vTaskDelete(NULL) as usual.
 *
 * @param[in]   spec        Task description; must be non-NULL with a valid fn
 * @param[in]   arg         Argument passed to the task function
 * @param[out]  out_handle  Optional; receives the created task handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  If spec, spec->fn or spec->name is NULL
 *       - ESP_ERR_NO_MEM       If the task could not be created
 */
esp_err_t app_task_create(const app_task_spec_t *spec, void *arg, TaskHandle_t *out_handle);

#ifdef __cplusplus
}
#endif
