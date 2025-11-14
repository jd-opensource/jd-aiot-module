#include "esp_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "hal_log.h"
#include "event_definitions.h"

static esp_event_loop_handle_t app_event_loop = NULL;

esp_err_t event_manager_init(void)
{
    esp_event_loop_args_t loop_args = {
        .queue_size = 20,
        .task_name = "app_event_loop",
        .task_priority = uxTaskPriorityGet(NULL) + 1,
        .task_stack_size = 4096,
        .task_core_id = tskNO_AFFINITY
    };

    esp_err_t ret = esp_event_loop_create(&loop_args, &app_event_loop);
    if (ret != ESP_OK) {
        hal_log_err("Failed to create event loop: %s", esp_err_to_name(ret));
        return ret;
    }

    hal_log_info("Application event loop created successfully");
    return ESP_OK;
}

esp_err_t event_manager_register_handler(esp_event_base_t event_base, int32_t event_id, esp_event_handler_t event_handler, void *event_handler_arg)
{
    if (app_event_loop == NULL) {
        hal_log_err("Event loop not initialized");
        return ESP_FAIL;
    }

    return esp_event_handler_register_with(app_event_loop, event_base, event_id, event_handler, event_handler_arg);
}

esp_err_t event_manager_post_event(int32_t event_id, void *event_data, size_t event_data_size, TickType_t ticks_to_wait)
{
    if (app_event_loop == NULL) {
        hal_log_err("Event loop not initialized");
        return ESP_FAIL;
    }

    return esp_event_post_to(app_event_loop, APP_EVENTS, event_id, event_data, event_data_size, ticks_to_wait);
}

esp_event_loop_handle_t event_manager_get_loop(void)
{
    return app_event_loop;
}

void event_manager_deinit(void)
{
    if (app_event_loop != NULL) {
        esp_event_loop_delete(app_event_loop);
        app_event_loop = NULL;
    }
}
