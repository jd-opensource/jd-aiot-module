#include "app_runtime.h"
#include "app_event.h"
#include "app_mem.h"
#include "app_service.h"

#include "joyinside_log.h"

#include "joyinside_kv.h"
#include "joyinside_timer.h"

#include "cJSON.h"
#include "esp_heap_caps.h"

static const char *TAG = "app_runtime";

/* 使 cJSON 从 PSRAM 分配内存，让大型 JSON 树稳定存放于外部 RAM
   （CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0 时默认堆位置不确定）。
   heap_caps_free 可释放两类内存。 */
static void *cjson_psram_malloc(size_t sz)
{
    return app_mem_alloc_psram(sz);
}

/* 初始化核心运行时基础设施。 */
esp_err_t app_runtime_init(void)
{
    cJSON_Hooks hooks = { .malloc_fn = cjson_psram_malloc,
                          .free_fn   = heap_caps_free };
    cJSON_InitHooks(&hooks);

    joyinside_kv_init();

    esp_err_t err = app_event_init();
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Init failed: event bus init returned %s", esp_err_to_name(err));
        return err;
    }

    esp_err_t timer_err = joyinside_timer_init();
    if (timer_err != ESP_OK) {
        joyinside_log_err(TAG, "Init failed: software timer init returned %s", esp_err_to_name(timer_err));
        return timer_err;
    }

    app_mem_dump("boot");
    joyinside_log_info(TAG, "Init 'app_runtime': core primitives ready");
    return ESP_OK;
}

/* 启动所有服务并进入事件循环。 */
void app_runtime_run(void)
{
    app_service_init_all();
    app_service_start_all();
    joyinside_log_info(TAG, "Run 'app_runtime': entering event loop");
    app_event_run();
}
