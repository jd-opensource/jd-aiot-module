#include "app_event.h"
#include "joyinside_err.h"
#include "app_mem.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "joyinside_log.h"

/* 事件队列能缓存的条数。 */
#define APP_EVENT_QUEUE_LEN                        32
/* 订阅槽位数。当前已有 33+ 个服务订阅（app_system 15、ai_cloud+reconnect 7、at_uart 4 等），
 * 这里给后续服务预留余量。 */
#define APP_EVENT_MAX_SUBS                         64

/* 事件订阅项。 */
typedef struct
{
    app_event_id_t      id;                        /* 订阅的事件主题。 */
    app_event_handler_t handler;                   /* 事件处理回调。 */
    void               *ctx;                       /* 回传给处理函数的上下文。 */
} app_event_sub_t;

static const char *TAG = "app_event";              /* 日志模块标签。 */
static QueueHandle_t s_queue;                      /* 事件传递队列。 */
static app_event_sub_t s_subs[APP_EVENT_MAX_SUBS]; /* 事件订阅表。 */
static size_t s_sub_count;                         /* 当前订阅项数量。 */

/**
 * @brief 初始化事件队列与订阅状态。
 * @return 成功返回 ESP_OK，队列分配失败返回 ESP_ERR_NO_MEM。
 */
esp_err_t app_event_init(void)
{
    /* 前置条件：队列已建过时，重复调用直接返回成功。 */
    if (s_queue)
    {
        return ESP_OK;
    }

    s_queue = xQueueCreate(APP_EVENT_QUEUE_LEN, sizeof(app_event_t));
    /* 前置条件：队列没分配出来时，事件总线无法工作。 */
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
    /* 前置条件：主题越界或处理函数为空时，参数无效。 */
    if (id <= APP_EVT_NONE || id >= APP_EVT_MAX || handler == NULL)
    {
        joyinside_log_err(TAG, "Subscribe failed: bad id %d or NULL handler", (int)id);
        return ESP_ERR_INVALID_ARG;
    }

    /* 第 1 步：已经订阅过同一主题、处理函数和上下文时，重复调用直接返回。 */
    for (size_t i = 0; i < s_sub_count; i++)
    {
        /* 三项都相同时视为同一条订阅。 */
        if (s_subs[i].id == id && s_subs[i].handler == handler && s_subs[i].ctx == ctx)
        {
            return ESP_OK;
        }
    }

    /* 第 2 步：订阅表满了就拒绝。 */
    if (s_sub_count >= APP_EVENT_MAX_SUBS)
    {
        joyinside_log_err(TAG, "Subscribe '%d': subscriber table full (%d)", (int)id,
                          APP_EVENT_MAX_SUBS);
        return JOYINSIDE_ERR_REGISTRY_FULL;
    }

    /* 第 3 步：追加到订阅表末尾，派发时按这个顺序回调。 */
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
    /* 前置条件：主题越界或处理函数为空时，参数无效。 */
    if (id <= APP_EVT_NONE || id >= APP_EVT_MAX || handler == NULL)
    {
        joyinside_log_err(TAG, "Unsubscribe failed: bad id %d or NULL handler", (int)id);
        return ESP_ERR_INVALID_ARG;
    }

    /* 逐项查找完全匹配的订阅。 */
    for (size_t i = 0; i < s_sub_count; i++)
    {
        /* 三项都相同时，把后面各项往前挪一格，保持订阅表紧凑。 */
        if (s_subs[i].id == id && s_subs[i].handler == handler && s_subs[i].ctx == ctx)
        {
            for (size_t j = i; j + 1 < s_sub_count; j++)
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

/* 检查发布参数：主题在范围内，负载长度不超上限，且声明有长度时给了数据地址。 */
static bool app_event_args_valid(app_event_id_t id, const void *data, size_t len)
{
    /* 前置条件：主题不大于保留值或达到边界值时，参数无效。 */
    if (id <= APP_EVT_NONE || id >= APP_EVT_MAX)
    {
        joyinside_log_err(TAG, "Post failed: id %d out of range", (int)id);
        return false;
    }
    /* 前置条件：负载超过硬上限，或声明有长度却没有数据地址时，参数无效。 */
    if (len > APP_EVENT_PAYLOAD_HEAP_MAX || (len > 0 && data == NULL))
    {
        joyinside_log_err(TAG, "Post '%d': bad payload (len=%u, data=%p)", (int)id, (unsigned)len,
                          data);
        return false;
    }
    return true;
}

/* 把负载复制进事件：放得下就内联存，放不下就另开一块 PSRAM 临时区。 */
static bool app_event_copy_payload(app_event_t *evt, app_event_id_t id, const void *data,
                                  size_t len)
{
    /* 第 1 步：负载放得下内联区时，直接复制到事件里。 */
    if (len <= APP_EVENT_PAYLOAD_MAX)
    {
        /* 零长度负载没有内容可复制。 */
        if (len > 0)
        {
            memcpy(evt->data, data, len);
        }
        return true;
    }

    /* 第 2 步：负载太大时改放 PSRAM，派发完由事件总线释放。 */
    evt->heap = app_mem_alloc_psram(len);
    /* 前置条件：临时区没分配出来时，负载带不出去。 */
    if (evt->heap == NULL)
    {
        joyinside_log_err(TAG, "Post '%d': OOM for %u-byte payload", (int)id, (unsigned)len);
        return false;
    }
    memcpy(evt->heap, data, len);
    return true;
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
    /* 前置条件：主题或负载参数不合法时，拒绝发布。 */
    if (!app_event_args_valid(id, data, len))
    {
        return ESP_ERR_INVALID_ARG;
    }

    /* 第 1 步：组事件并复制负载，负载所有权仍归调用方。 */
    app_event_t evt =
    {
        .id = id,
        .len = len,
        .heap = NULL
    };

    if (!app_event_copy_payload(&evt, id, data, len))
    {
        return ESP_ERR_NO_MEM;
    }

    /* 第 2 步：入队；队列满时释放溢出块并丢掉这个事件。 */
    if (xQueueSend(s_queue, &evt, 0) != pdTRUE)
    {
        joyinside_log_warn(TAG, "Post '%d': event queue full, event dropped", (int)id);
        app_mem_free(evt.heap);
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

    /* 队列取到事件就一直派发下去。 */
    while (xQueueReceive(s_queue, &evt, portMAX_DELAY) == pdTRUE)
    {
        /* 按订阅表顺序回调，注册顺序就是回调顺序。 */
        for (size_t i = 0; i < s_sub_count; i++)
        {
            /* 订阅主题与当前事件主题相同时调用处理函数。 */
            if (s_subs[i].id == evt.id)
            {
                s_subs[i].handler(&evt, s_subs[i].ctx);
            }
        }
        /* 所有订阅者执行完毕后，释放可能分配的溢出块。 */
        app_mem_free(evt.heap);
    }
}
