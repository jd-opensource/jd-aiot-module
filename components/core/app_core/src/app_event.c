#include "app_event.h"
#include "joyinside_err.h"
#include "app_mem.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "joyinside_log.h"

#define APP_EVENT_QUEUE_LEN  32
/* 订阅槽位。当前已有 33+ 个服务订阅（app_system 15、
   ai_cloud+reconnect 7、at_uart 4 等），为后续服务预留余量。 */
#define APP_EVENT_MAX_SUBS   64

/* 事件订阅项。 */
typedef struct
{
    app_event_id_t      id;       /* 订阅的事件主题。 */
    app_event_handler_t handler;  /* 事件处理回调。 */
    void               *ctx;      /* 回传给处理函数的上下文。 */
} app_event_sub_t;

static const char *TAG = "app_event";                    /* 日志模块标签。 */
static QueueHandle_t s_queue;                            /* 事件传递队列。 */
static app_event_sub_t s_subs[APP_EVENT_MAX_SUBS];       /* 事件订阅表。 */
static size_t s_sub_count;                               /* 当前订阅项数量。 */

/**
 * @brief 初始化事件队列与订阅状态。
 * @return 成功返回 ESP_OK，队列分配失败返回 ESP_ERR_NO_MEM。
 */
esp_err_t app_event_init(void)
{
    /* 事件队列已存在时保持幂等并直接成功。 */
    if (s_queue)
    {
        return ESP_OK;
    }
    s_queue = xQueueCreate(APP_EVENT_QUEUE_LEN, sizeof(app_event_t));

    /* 事件队列分配失败时无法初始化事件总线。 */
    if (!s_queue)
    {
        joyinside_log_err(TAG, "Init failed: could not allocate event queue");
        return ESP_ERR_NO_MEM;
    }
    s_sub_count = 0;
    return ESP_OK;
}

/**
 * @brief 订阅指定事件。
 * @param[in] id 待订阅事件主题。
 * @param[in] handler 事件处理回调。
 * @param[in] ctx 回传给处理函数的上下文。
 * @return 成功返回 ESP_OK，否则返回参数或容量错误。
 */
esp_err_t app_event_subscribe(app_event_id_t id, app_event_handler_t handler, void *ctx)
{
    /* 主题不大于保留值、达到边界值或处理函数为空时参数无效。 */
    if (id <= APP_EVT_NONE || id >= APP_EVT_MAX || handler == NULL)
    {
        joyinside_log_err(TAG, "Subscribe failed: bad id %d or NULL handler", (int)id);
        return ESP_ERR_INVALID_ARG;
    }

    /* 重复订阅相同主题、处理函数和上下文时不执行操作，避免重复调用。 */
    for (size_t i = 0; i < s_sub_count; i++) /* 当前订阅项索引。 */
    {
        /* 主题、处理函数和上下文均相同时视为同一订阅。 */
        if (s_subs[i].id == id && s_subs[i].handler == handler && s_subs[i].ctx == ctx)
        {
            return ESP_OK;
        }
    }

    /* 订阅数量达到表容量时拒绝新增订阅。 */
    if (s_sub_count >= APP_EVENT_MAX_SUBS)
    {
        joyinside_log_err(TAG, "Subscribe '%d': subscriber table full (%d)", (int)id, APP_EVENT_MAX_SUBS);
        return JOYINSIDE_ERR_REGISTRY_FULL;
    }
    s_subs[s_sub_count].id = id;
    s_subs[s_sub_count].handler = handler;
    s_subs[s_sub_count].ctx = ctx;
    s_sub_count++;
    return ESP_OK;
}

/**
 * @brief 取消指定事件订阅。
 * @param[in] id 待取消订阅的事件主题。
 * @param[in] handler 订阅时使用的事件处理回调。
 * @param[in] ctx 订阅时使用的上下文。
 * @return 成功返回 ESP_OK，否则返回参数错误或 ESP_ERR_NOT_FOUND。
 */
esp_err_t app_event_unsubscribe(app_event_id_t id, app_event_handler_t handler, void *ctx)
{
    /* 主题不大于保留值、达到边界值或处理函数为空时参数无效。 */
    if (id <= APP_EVT_NONE || id >= APP_EVT_MAX || handler == NULL)
    {
        joyinside_log_err(TAG, "Unsubscribe failed: bad id %d or NULL handler", (int)id);
        return ESP_ERR_INVALID_ARG;
    }

    /* 逐项查找完全匹配的订阅。 */
    for (size_t i = 0; i < s_sub_count; i++) /* 当前订阅项索引。 */
    {
        /* 主题、处理函数和上下文均相同时移除该订阅。 */
        if (s_subs[i].id == id && s_subs[i].handler == handler && s_subs[i].ctx == ctx)
        {
            /* 下移后续项以保持表紧凑，便于派发时线性遍历。 */
            for (size_t j = i; j + 1 < s_sub_count; j++) /* 当前待下移位置索引。 */
            {
                s_subs[j] = s_subs[j + 1];
            }
            s_sub_count--;
            return ESP_OK;
        }
    }
    return ESP_ERR_NOT_FOUND;
}

/**
 * @brief 发布无负载事件。
 * @param[in] id 待发布事件主题。
 * @return 事件发布结果。
 */
esp_err_t app_event_post(app_event_id_t id)
{
    return app_event_post_data(id, NULL, 0);
}

/**
 * @brief 发布带负载事件。
 * @param[in] id 待发布事件主题。
 * @param[in] data 待复制负载地址。
 * @param[in] len 待复制负载字节数。
 * @return 成功返回 ESP_OK，否则返回参数或内存错误。
 */
esp_err_t app_event_post_data(app_event_id_t id, const void *data, size_t len)
{
    /* 主题不大于保留值或达到边界值时拒绝发布。 */
    if (id <= APP_EVT_NONE || id >= APP_EVT_MAX)
    {
        joyinside_log_err(TAG, "Post failed: id %d out of range", (int)id);
        return ESP_ERR_INVALID_ARG;
    }

    /* 负载超过硬上限，或负载非空但数据地址为空时参数无效。 */
    if (len > APP_EVENT_PAYLOAD_HEAP_MAX || (len > 0 && data == NULL))
    {
        joyinside_log_err(TAG, "Post '%d': bad payload (len=%u, data=%p)",
                          (int)id, (unsigned)len, data);
        return ESP_ERR_INVALID_ARG;
    }

    /* 始终复制负载（所有权仍归调用方）：小事件内联存储，
       其余存入临时 PSRAM 块，派发后由事件总线释放。 */
    app_event_t evt =
    {
        .id = id,
        .len = len,
        .heap = NULL
    }; /* 待入队事件及其负载存储状态。 */

    /* 负载超过内联容量时改用 PSRAM 临时块。 */
    if (len > APP_EVENT_PAYLOAD_MAX)
    {
        evt.heap = app_mem_alloc_psram(len);

        /* PSRAM 临时块分配失败时无法发布负载。 */
        if (evt.heap == NULL)
        {
            joyinside_log_err(TAG, "Post '%d': OOM for %u-byte payload", (int)id, (unsigned)len);
            return ESP_ERR_NO_MEM;
        }
        memcpy(evt.heap, data, len);
    }
    /* 负载可内联且长度非零时复制到事件内联区。 */
    else if (len > 0)
    {
        memcpy(evt.data, data, len);
    }

    /* 队列无空间时丢弃事件并释放可能分配的溢出块。 */
    if (xQueueSend(s_queue, &evt, 0) != pdTRUE)
    {
        joyinside_log_warn(TAG, "Post '%d': event queue full, event dropped", (int)id);
        app_mem_free(evt.heap);   /* 可安全传入 NULL；释放已分配的溢出块 */
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/**
 * @brief 在当前任务中持续派发事件。
 * @return 无返回值。
 */
void app_event_run(void)
{
    app_event_t evt; /* 当前从队列取出的事件。 */

    /* 队列持续成功返回事件时永久派发。 */
    while (xQueueReceive(s_queue, &evt, portMAX_DELAY) == pdTRUE)
    {
        /* 逐项查找并调用当前事件的订阅者。 */
        for (size_t i = 0; i < s_sub_count; i++) /* 当前订阅项索引。 */
        {
            /* 订阅主题与当前事件主题相同时调用处理函数。 */
            if (s_subs[i].id == evt.id)
            {
                s_subs[i].handler(&evt, s_subs[i].ctx);
            }
        }
        /* 所有订阅者执行完毕后释放溢出块（若有）。 */
        app_mem_free(evt.heap);
    }
}
