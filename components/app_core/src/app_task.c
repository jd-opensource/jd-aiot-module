#include "app_task.h"

#include "freertos/idf_additions.h"

#include "esp_log.h"

static const char *TAG = "app_task";

esp_err_t app_task_create(const app_task_spec_t *spec, void *arg, TaskHandle_t *out_handle)
{
    if (spec == NULL || spec->fn == NULL || spec->name == NULL) {
        ESP_LOGE(TAG, "Create failed: spec, fn or name is NULL");
        return ESP_ERR_INVALID_ARG;
    }

    BaseType_t ok;
    if (spec->caps != 0) {
        ok = xTaskCreatePinnedToCoreWithCaps(spec->fn, spec->name, spec->stack_bytes, arg,
                                             spec->priority, out_handle, spec->core_id, spec->caps);
    } else {
        ok = xTaskCreatePinnedToCore(spec->fn, spec->name, spec->stack_bytes, arg,
                                     spec->priority, out_handle, spec->core_id);
    }

    if (ok != pdPASS) {
        ESP_LOGE(TAG, "Create '%s' failed: out of memory (stack %u)",
                 spec->name, (unsigned)spec->stack_bytes);
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "Create '%s': prio %u core %d stack %u",
             spec->name, (unsigned)spec->priority, (int)spec->core_id, (unsigned)spec->stack_bytes);
    return ESP_OK;
}
