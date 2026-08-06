#include "app_event.h"
#include "joyinside_err.h"
#include "app_mem.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "joyinside_log.h"

#define APP_EVENT_QUEUE_LEN  32
/* Subscription slots. 33+ services currently subscribe (app_system 15,
   ai_cloud+reconnect 7, at_uart 4, ...); keep headroom for future services. */
#define APP_EVENT_MAX_SUBS   64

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
    s_queue = xQueueCreate(APP_EVENT_QUEUE_LEN, sizeof(app_event_t));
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
    /* Idempotent: re-subscribing the same id+handler is a no-op. Guards against
       a service whose init runs twice (e.g. after a future soft re-init)
       dispatching its handler twice per event. */
    for (size_t i = 0; i < s_sub_count; i++) {
        if (s_subs[i].id == id && s_subs[i].handler == handler && s_subs[i].ctx == ctx) {
            return ESP_OK;
        }
    }
    if (s_sub_count >= APP_EVENT_MAX_SUBS) {
        joyinside_log_err(TAG, "Subscribe '%d': subscriber table full (%d)", (int)id, APP_EVENT_MAX_SUBS);
        return JOYINSIDE_ERR_REGISTRY_FULL;
    }
    s_subs[s_sub_count].id = id;
    s_subs[s_sub_count].handler = handler;
    s_subs[s_sub_count].ctx = ctx;
    s_sub_count++;
    return ESP_OK;
}

esp_err_t app_event_unsubscribe(app_event_id_t id, app_event_handler_t handler, void *ctx)
{
    if (id <= APP_EVT_NONE || id >= APP_EVT_MAX || handler == NULL) {
        joyinside_log_err(TAG, "Unsubscribe failed: bad id %d or NULL handler", (int)id);
        return ESP_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < s_sub_count; i++) {
        if (s_subs[i].id == id && s_subs[i].handler == handler && s_subs[i].ctx == ctx) {
            /* Shift the tail down to keep the table compact (dispatch walks it linearly). */
            for (size_t j = i; j + 1 < s_sub_count; j++) {
                s_subs[j] = s_subs[j + 1];
            }
            s_sub_count--;
            return ESP_OK;
        }
    }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t app_event_post(app_event_id_t id)
{
    return app_event_post_data(id, NULL, 0);
}

esp_err_t app_event_post_data(app_event_id_t id, const void *data, size_t len)
{
    if (id <= APP_EVT_NONE || id >= APP_EVT_MAX) {
        joyinside_log_err(TAG, "Post failed: id %d out of range", (int)id);
        return ESP_ERR_INVALID_ARG;
    }
    if (len > APP_EVENT_PAYLOAD_HEAP_MAX || (len > 0 && data == NULL)) {
        joyinside_log_err(TAG, "Post '%d': bad payload (len=%u, data=%p)",
                          (int)id, (unsigned)len, data);
        return ESP_ERR_INVALID_ARG;
    }
    /* Payload is always copied (caller keeps ownership): inline for small
       events, else into a transient PSRAM block this bus frees after dispatch. */
    app_event_t evt = { .id = id, .len = len, .heap = NULL };
    if (len > APP_EVENT_PAYLOAD_MAX) {
        evt.heap = app_mem_alloc_psram(len);
        if (evt.heap == NULL) {
            joyinside_log_err(TAG, "Post '%d': OOM for %u-byte payload", (int)id, (unsigned)len);
            return ESP_ERR_NO_MEM;
        }
        memcpy(evt.heap, data, len);
    } else if (len > 0) {
        memcpy(evt.data, data, len);
    }

    if (xQueueSend(s_queue, &evt, 0) != pdTRUE) {
        joyinside_log_warn(TAG, "Post '%d': event queue full, event dropped", (int)id);
        app_mem_free(evt.heap);   /* NULL-safe; releases the spill block if we made one */
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void app_event_run(void)
{
    app_event_t evt;
    while (xQueueReceive(s_queue, &evt, portMAX_DELAY) == pdTRUE) {
        for (size_t i = 0; i < s_sub_count; i++) {
            if (s_subs[i].id == evt.id) {
                s_subs[i].handler(&evt, s_subs[i].ctx);
            }
        }
        /* Release the spill block (if any) now every subscriber has run. */
        app_mem_free(evt.heap);
    }
}
