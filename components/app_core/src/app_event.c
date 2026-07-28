#include "app_event.h"
#include "app_err.h"

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "joyinside_log.h"

#define APP_EVENT_QUEUE_LEN  32
#define APP_EVENT_MAX_SUBS   32

typedef struct {
    app_event_id_t      id;
    app_event_handler_t handler;
    void               *ctx;
} app_event_sub_t;

static const char *TAG = "app_event";
static QueueHandle_t s_queue;
static app_event_sub_t s_subs[APP_EVENT_MAX_SUBS];
static size_t s_sub_count;

esp_err_t app_event_init(void)
{
    if (s_queue) {
        return ESP_OK;
    }
    s_queue = xQueueCreate(APP_EVENT_QUEUE_LEN, sizeof(int));
    if (!s_queue) {
        joyinside_log_err(TAG, "Init failed: could not allocate event queue");
        return ESP_ERR_NO_MEM;
    }
    s_sub_count = 0;
    return ESP_OK;
}

esp_err_t app_event_subscribe(app_event_id_t id, app_event_handler_t handler, void *ctx)
{
    if (id <= APP_EVT_NONE || id >= APP_EVT_MAX || handler == NULL) {
        joyinside_log_err(TAG, "Subscribe failed: bad id %d or NULL handler", (int)id);
        return ESP_ERR_INVALID_ARG;
    }
    if (s_sub_count >= APP_EVENT_MAX_SUBS) {
        joyinside_log_err(TAG, "Subscribe '%d': subscriber table full (%d)", (int)id, APP_EVENT_MAX_SUBS);
        return APP_ERR_REGISTRY_FULL;
    }
    s_subs[s_sub_count].id = id;
    s_subs[s_sub_count].handler = handler;
    s_subs[s_sub_count].ctx = ctx;
    s_sub_count++;
    return ESP_OK;
}

esp_err_t app_event_post(app_event_id_t id)
{
    if (id <= APP_EVT_NONE || id >= APP_EVT_MAX) {
        joyinside_log_err(TAG, "Post failed: id %d out of range", (int)id);
        return ESP_ERR_INVALID_ARG;
    }
    int event = (int)id;
    if (xQueueSend(s_queue, &event, 0) != pdTRUE) {
        joyinside_log_warn(TAG, "Post '%d': event queue full, event dropped", (int)id);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void app_event_run(void)
{
    int event = 0;
    while (xQueueReceive(s_queue, &event, portMAX_DELAY) == pdTRUE) {
        for (size_t i = 0; i < s_sub_count; i++) {
            if (s_subs[i].id == (app_event_id_t)event) {
                s_subs[i].handler(event, s_subs[i].ctx);
            }
        }
    }
}
