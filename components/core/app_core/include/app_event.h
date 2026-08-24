/*
 * app_event.h — typed event bus on a FreeRTOS queue.
 *
 * Services decouple by posting/subscribing to topics; dispatch runs on the
 * main control task (app_event_run).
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
 * @brief  Application event topics (stable ids; 0 reserved as unset)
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
    APP_EVT_NEAR_WAKE_WIN,        /*!< Nearest-wake arbitration won (or bypassed); respond */
    APP_EVT_VOLUME_CHANGED,       /*!< Speaker volume changed; payload is int volume */
    APP_EVT_AUDIO_ENABLE_CHANGED, /*!< Mic/audio-enable changed; payload is uint8_t enabled */
    APP_EVT_AI_REPLY_FINISHED,    /*!< A cloud reply finished playing (US673 0x020d) */
    APP_EVT_OFFLINE_KEYWORD,      /*!< US673 local ASR text (0x0309); payload is raw UTF-8 bytes */
    APP_EVT_OFFLINE_ASR_TIMEOUT,  /*!< US673 local ASR window ended (0x0120) */

    /* System control */
    APP_EVT_SYS_STATE_CHANGED,    /*!< app_system state changed; payload is uint8_t app_sys_state_t */
    APP_EVT_OTA_START,            /*!< OTA requested (combined/MCU); stop audiobook before flashing */
    APP_EVT_MCU_OTA_END,          /*!< MCU OTA 结束，恢复语音状态 */
    APP_EVT_REBOOT,               /*!< Reboot the device */
    APP_EVT_FACTORY_RESET,        /*!< Clear config and reboot */
    APP_EVT_SLEEP,                /*!< Enter deep sleep; wake via IO2 (EXT1) = reset */

    APP_EVT_US673_RESTARTED,      /*!< US673 unexpectedly re-initialized mid-session */
    APP_EVT_MAX,                  /*!< Sentinel; not a valid topic */
} app_event_id_t;

/**
 * @brief  Max payload carried inline (by value) in the queue element
 *
 *         Larger payloads spill to a bus-owned heap block instead
 *         (see app_event_post_data / APP_EVENT_PAYLOAD_HEAP_MAX).
 */
#define APP_EVENT_PAYLOAD_MAX  128

/**
 * @brief  Hard upper bound on a single event's payload
 *
 *         Larger payloads travel in a transient PSRAM block the bus frees
 *         after dispatch; posts above this cap are rejected.
 */
#define APP_EVENT_PAYLOAD_HEAP_MAX  2048

/**
 * @brief  A queued event: topic id plus optional payload
 *
 *         Payload is inline in @c data or in a bus-owned heap block at @c heap;
 *         the bus owns it for its whole life, so the pointer handed to
 *         handlers is valid only for the duration of the call.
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
 * @return  Pointer to @p evt->len payload bytes, or NULL when no payload
 */
static inline const void *app_event_payload(const app_event_t *evt)
{
    return evt->heap ? evt->heap : (evt->len ? (const void *)evt->data : NULL);
}

/**
 * @brief  Event handler; invoked on the dispatch task, must not block
 *
 * @param[in]  evt  Dispatched event; pointer valid only for this call
 * @param[in]  ctx  Context supplied at subscribe time
 */
typedef void (*app_event_handler_t)(const app_event_t *evt, void *ctx);

/**
 * @brief  Initialise the event bus (queue + dispatch state); call once
 *
 * @note   No task is created; dispatch runs via app_event_run() on the caller's task.
 *
 * @return  ESP_OK, or ESP_ERR_NO_MEM if the queue could not be allocated
 */
esp_err_t app_event_init(void);

/**
 * @brief  Subscribe a handler to a topic; same (id, handler, ctx) is a no-op
 *
 * @param[in]  id       Topic (0 < id < APP_EVT_MAX)
 * @param[in]  handler  Callback; must be non-NULL and non-blocking
 * @param[in]  ctx      Opaque context passed back to the handler
 *
 * @return  ESP_OK, ESP_ERR_INVALID_ARG, or JOYINSIDE_ERR_REGISTRY_FULL
 */
esp_err_t app_event_subscribe(app_event_id_t id, app_event_handler_t handler, void *ctx);

/**
 * @brief  Remove a subscription (must match the subscribe-time triple)
 *
 * @note   Visible to the next dispatched event; for the low-power shutdown path.
 *
 * @return  ESP_OK, ESP_ERR_INVALID_ARG, or ESP_ERR_NOT_FOUND
 */
esp_err_t app_event_unsubscribe(app_event_id_t id, app_event_handler_t handler, void *ctx);

/**
 * @brief  Post a topic, no payload (non-blocking)
 *
 * @return  ESP_OK, ESP_ERR_INVALID_ARG, or ESP_ERR_NO_MEM if the queue is full (dropped)
 */
esp_err_t app_event_post(app_event_id_t id);

/**
 * @brief  Post a topic with a payload (always copied; caller keeps ownership)
 *
 * @param[in]  id    Topic (0 < id < APP_EVT_MAX)
 * @param[in]  data  Payload to copy, or NULL when @p len is 0
 * @param[in]  len   Payload length (0 <= len <= APP_EVENT_PAYLOAD_HEAP_MAX)
 * @return  ESP_OK, ESP_ERR_INVALID_ARG, or ESP_ERR_NO_MEM (heap fail / queue full, dropped)
 */
esp_err_t app_event_post_data(app_event_id_t id, const void *data, size_t len);

/**
 * @brief  Run the dispatch loop on the calling task (blocks forever)
 */
void app_event_run(void);

#ifdef __cplusplus
}
#endif
