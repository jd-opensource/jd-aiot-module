#include "app_runtime.h"
#include "app_event.h"
#include "app_mem.h"
#include "app_service.h"

#include "joyinside_log.h"

#include "joyinside_kv.h"
#include "joyinside_timer.h"

#include "cJSON.h"
#include "esp_heap_caps.h"

static const char *TAG = "app_runtime"; /* 日志模块标签。 */

/**
 * @brief 使 cJSON 从 PSRAM 分配内存，让大型 JSON 树稳定存放于外部 RAM。
 * @param[in] sz 待分配字节数。
 * @return PSRAM 内存块指针；失败时返回 NULL。
 * @note CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0 时默认堆位置不确定，
 *       heap_caps_free 可释放两类内存。
 */
static void *cjson_psram_malloc(size_t sz)
{
    return app_mem_alloc_psram(sz);
}

/**
 * @brief 初始化核心运行时基础设施。
 * @return 成功返回 ESP_OK，否则返回对应初始化错误码。
 */
esp_err_t app_runtime_init(void)
{
    cJSON_Hooks hooks =
    {
        .malloc_fn = cjson_psram_malloc,
        .free_fn   = heap_caps_free
    }; /* cJSON 的 PSRAM 分配与通用释放钩子。 */
    cJSON_InitHooks(&hooks);

    joyinside_kv_init();

    esp_err_t err = app_event_init(); /* 事件总线初始化结果。 */

    /* 事件总线初始化失败时终止运行时初始化。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Init failed: event bus init returned %s", esp_err_to_name(err));
        return err;
    }

    esp_err_t timer_err = joyinside_timer_init(); /* 软件定时器初始化结果。 */

    /* 软件定时器初始化失败时终止运行时初始化。 */
    if (timer_err != ESP_OK)
    {
        joyinside_log_err(TAG, "Init failed: software timer init returned %s", esp_err_to_name(timer_err));
        return timer_err;
    }

    app_mem_dump("boot");
    joyinside_log_info(TAG, "Init 'app_runtime': core primitives ready");
    return ESP_OK;
}

/**
 * @brief 启动所有服务并进入事件循环。
 * @return 无返回值。
 */
void app_runtime_run(void)
{
    app_service_init_all();
    app_service_start_all();
    joyinside_log_info(TAG, "Run 'app_runtime': entering event loop");
    app_event_run();
}
