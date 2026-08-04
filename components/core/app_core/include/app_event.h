/*
 * app_event.h — application event bus.
 *
 * A typed topic layer on its own FreeRTOS queue: the queue feeds a dispatch
 * loop that runs on the main control task. Services decouple by posting/
 * subscribing to topics instead of calling each other.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "joyinside_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Application event topics
 *
 *         Stable id namespace for the event bus. Values are plain ints on the
 *         wire; keep 0 reserved so an unset event is never dispatched.
 */
typedef enum {
    APP_EVT_NONE = 0,             /*!< Reserved; never posted */

    /* Boot / provisioning spine */
    APP_EVT_INFO_CHECK,           /*!< Validate device identity/provisioning info */
    APP_EVT_WIFI_CONNECT_START,   /*!< Begin Wi-Fi association */
    APP_EVT_WIFI_STOP,            /*!< Stop/disconnect Wi-Fi */
    APP_EVT_PREPARE_INIT,         /*!< Fetch certs/botid before cloud connect */
    APP_EVT_NET_READY,            /*!< Got IP; network usable */
    APP_EVT_NTP_SYNCED,           /*!< NTP time synchronised; payload is uint64_t unix seconds */
    APP_EVT_CLOUD_CONNECT,        /*!< Begin cloud connect(s) */

    /* Cloud state (control-plane + data-plane) */
    APP_EVT_IOT_CLOUD_CONNECTED,     /*!< IoT (xiot) cloud connected */
    APP_EVT_IOT_CLOUD_DISCONNECTED,  /*!< IoT cloud disconnected */
    APP_EVT_AI_CLOUD_CONNECTED,      /*!< AI dialog (WS) cloud connected */
    APP_EVT_AI_CLOUD_DISCONNECTED,   /*!< AI cloud disconnected */
    APP_EVT_AI_CLOUD_ERROR,          /*!< AI cloud connect error */

    /* BLE provisioning */
    APP_EVT_BLE_START,            /*!< Start BLE provisioning server */
    APP_EVT_BLE_STOP,             /*!< Stop BLE provisioning server */

    /* Voice interaction */
    APP_EVT_WAKEUP,               /*!< US673 reported a wake word */
    APP_EVT_VOLUME_CHANGED,       /*!< Speaker volume changed; payload is int volume */
    APP_EVT_AUDIO_ENABLE_CHANGED, /*!< Mic/audio-enable changed; payload is uint8_t enabled */
    APP_EVT_AI_REPLY_FINISHED,    /*!< A cloud reply finished playing (US673 0x020d) */

    /* System control */
    APP_EVT_SYS_STATE_CHANGED,    /*!< app_system state changed; payload is uint8_t app_sys_state_t */
    APP_EVT_REBOOT,               /*!< Reboot the device */
    APP_EVT_FACTORY_RESET,        /*!< Clear config and reboot */
    APP_EVT_SLEEP,                /*!< Enter deep sleep; wake via IO2 (EXT1) = reset */

    APP_EVT_MAX,                  /*!< Sentinel; not a valid topic */
} app_event_id_t;

/**
 * @brief  Max payload carried *inline* (by value) inside the queued event
 *
 *         Payloads up to this size travel by value in the queue element (copied
 *         at post, readable during dispatch): no heap, no ownership, no lifetime
 *         rules. This covers the common small events (state bytes, volume,
 *         timestamps). Larger payloads spill to a bus-owned heap block instead
 *         (see app_event_post_data / APP_EVENT_PAYLOAD_HEAP_MAX). The queue
 *         element grows by this much; keep it modest.
 */
#define APP_EVENT_PAYLOAD_MAX  128

/**
 * @brief  Hard upper bound on a single event's payload, in bytes
 *
 *         Payloads in (APP_EVENT_PAYLOAD_MAX, APP_EVENT_PAYLOAD_HEAP_MAX] are
 *         carried in a transient PSRAM block the bus owns and frees after
 *         dispatch. A defensive cap: the largest real payload on this bus is a
 *         ~500 B AT control frame; posts above this are rejected.
 */
#define APP_EVENT_PAYLOAD_HEAP_MAX  2048

/**
 * @brief  A dispatched event: topic id plus an optional payload
 *
 *         Value type held in the queue. The payload is either inline in @c data
 *         (len <= APP_EVENT_PAYLOAD_MAX) or in a bus-owned heap block at @c heap
 *         (larger). Either way the bus owns the payload storage for its whole
 *         life: copied in at post time, released after dispatch — so the pointer
 *         handed to handlers is valid only for the duration of the call.
 *
 *         Handlers should read the payload via app_event_payload() + @c len and
 *         must not retain the pointer or free anything.
 */
typedef struct {
    app_event_id_t id;    /*!< Topic that was posted */
    size_t         len;   /*!< Payload length in bytes (0 = no payload) */
    void          *heap;  /*!< Internal: bus-owned heap payload when non-NULL; else payload is inline */
    uint8_t        data[APP_EVENT_PAYLOAD_MAX];  /*!< Internal: inline payload when @c heap is NULL */
} app_event_t;

/**
 * @brief  Payload pointer for an event, regardless of inline/heap storage
 *
 * @param[in]  evt  The dispatched event
 *
 * @return  Pointer to @p evt->len payload bytes, or NULL when there is no
 *          payload. Valid only for the duration of the handler call.
 */
static inline const void *app_event_payload(const app_event_t *evt)
{
    return evt->heap ? evt->heap : (evt->len ? (const void *)evt->data : NULL);
}

/**
 * @brief  Event handler callback
 *
 *         Invoked on the event-dispatch (main control) task. Handlers MUST NOT
 *         block: any long/blocking work belongs in a dedicated service task.
 *
 * @param[in]  evt  The dispatched event (topic id + inline payload). Valid only
 *                  for the duration of this call; copy out anything you keep.
 * @param[in]  ctx  The context pointer supplied at subscribe time
 */
typedef void (*app_event_handler_t)(const app_event_t *evt, void *ctx);

/**
 * @brief  Initialise the event bus (queue + dispatch state)
 *
 * @note   Call once, before any subscribe/post. Does not create a task; the
 *         dispatch loop runs via app_event_run() on the caller's task.
 *
 * @return
 *       - ESP_OK        On success
 *       - ESP_ERR_NO_MEM  If the queue or bus state could not be allocated
 */
esp_err_t app_event_init(void);

/**
 * @brief  Subscribe a handler to a topic
 *
 * @note   Multiple handlers may subscribe to the same topic; all are invoked,
 *         in subscription order, on the dispatch task. Subscribing the same
 *         (id, handler, ctx) triple twice is idempotent: the second call is a
 *         no-op, so a re-initialised service never double-dispatches.
 *
 * @param[in]  id       Topic to subscribe to (0 < id < APP_EVT_MAX)
 * @param[in]  handler  Callback; must be non-NULL and non-blocking
 * @param[in]  ctx      Opaque context passed back to the handler
 *
 * @return
 *       - ESP_OK                On success (or already subscribed)
 *       - ESP_ERR_INVALID_ARG   If id is out of range or handler is NULL
 *       - JOYINSIDE_ERR_REGISTRY_FULL  If the subscriber table is full
 */
esp_err_t app_event_subscribe(app_event_id_t id, app_event_handler_t handler, void *ctx);

/**
 * @brief  Unsubscribe a handler from a topic
 *
 * @note   Must match the exact (id, handler, ctx) triple used at subscribe
 *         time. Safe to call from outside the dispatch task; the change is
 *         visible to the next dispatched event. Intended for the low-power /
 *         graceful-shutdown path (see app_service stop/deinit).
 *
 * @param[in]  id       Topic to unsubscribe from
 * @param[in]  handler  Handler registered at subscribe time
 * @param[in]  ctx      Context registered at subscribe time
 *
 * @return
 *       - ESP_OK             If the subscription was found and removed
 *       - ESP_ERR_INVALID_ARG  If id is out of range or handler is NULL
 *       - ESP_ERR_NOT_FOUND  If no matching subscription exists
 */
esp_err_t app_event_unsubscribe(app_event_id_t id, app_event_handler_t handler, void *ctx);

/**
 * @brief  Post a topic to the bus, no payload (non-blocking)
 *
 * @param[in]  id  Topic to post (0 < id < APP_EVT_MAX)
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  If id is out of range
 *       - ESP_ERR_NO_MEM       If the event queue is full (event dropped)
 */
esp_err_t app_event_post(app_event_id_t id);

/**
 * @brief  Post a topic to the bus with a payload (non-blocking)
 *
 * @note   @p data is always copied — the caller keeps ownership of its buffer
 *         and it need not outlive this call. Payloads up to
 *         APP_EVENT_PAYLOAD_MAX are copied inline into the queued event (no
 *         heap); larger payloads (up to APP_EVENT_PAYLOAD_HEAP_MAX) are copied
 *         into a transient PSRAM block the bus owns and frees after dispatch.
 *
 * @param[in]  id    Topic to post (0 < id < APP_EVT_MAX)
 * @param[in]  data  Payload to copy, or NULL when @p len is 0
 * @param[in]  len   Payload length in bytes (0 <= len <= APP_EVENT_PAYLOAD_HEAP_MAX)
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  If id is out of range, len > APP_EVENT_PAYLOAD_HEAP_MAX,
 *                              or len > 0 with data == NULL
 *       - ESP_ERR_NO_MEM       If the heap payload could not be allocated, or the
 *                              event queue is full (event dropped)
 */
esp_err_t app_event_post_data(app_event_id_t id, const void *data, size_t len);

/**
 * @brief  Run the event-dispatch loop on the calling task
 *
 * @note   Blocks forever, delivering events to handlers. Intended to be the
 *         last call in app_main's control task.
 */
void app_event_run(void);

#ifdef __cplusplus
}
#endif
