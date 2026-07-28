#include "app_runtime.h"
#include "app_event.h"
#include "app_mem.h"
#include "app_service.h"

#include "joyinside_log.h"

#include "joyinside_kv.h"
#include "joyinside_timer.h"

static const char *TAG = "app_runtime";

esp_err_t app_runtime_init(void)
{
    joyinside_kv_init();

    esp_err_t err = app_event_init();
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Init failed: event bus init returned %s", esp_err_to_name(err));
        return err;
    }

    if (joyinside_timer_init() != 0) {
        joyinside_log_err(TAG, "Init failed: software timer init error");
        return ESP_FAIL;
    }

    app_mem_dump("boot");
    joyinside_log_info(TAG, "Init 'app_runtime': core primitives ready");
    return ESP_OK;
}

void app_runtime_run(void)
{
    app_service_init_all();
    app_service_start_all();
    joyinside_log_info(TAG, "Run 'app_runtime': entering event loop");
    app_event_run();
}
