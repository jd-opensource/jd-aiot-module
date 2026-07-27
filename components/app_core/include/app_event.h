/*
 * app_event.h — application event bus.
 *
 * A typed topic layer over the reused joyinside_event pump: a single FreeRTOS
 * queue feeds a dispatch loop that runs on the main control task. Services
 * decouple by posting/subscribing to topics instead of calling each other.
 */

#pragma once

#include "esp_err.h"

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
    APP_EVT_NTP_SYNCED,           /*!< NTP time synchronised */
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
    APP_EVT_VOLUME_CHANGED,       /*!< Speaker volume updated in KV; apply it to US673 */
    APP_EVT_AUDIO_ENABLE_CHANGED, /*!< Mic/audio-enable toggled; read drv_us673_get_wake_enable() */
    APP_EVT_AI_REPLY_FINISHED,    /*!< A cloud reply finished playing (US673 0x020d) */

    /* System control */
    APP_EVT_SYS_STATE_CHANGED,    /*!< app_system state changed; read app_system_get_state() */
    APP_EVT_REBOOT,               /*!< Reboot the device */
    APP_EVT_FACTORY_RESET,        /*!< Clear config and reboot */

    APP_EVT_MAX,                  /*!< Sentinel; not a valid topic */
} app_event_id_t;

/**
 * @brief  Event handler callback
 *
 *         Invoked on the event-dispatch (main control) task. Handlers MUST NOT
 *         block: any long/blocking work belongs in a dedicated service task.
 *
 * @param[in]  event_id  The app_event_id_t value that was posted
 * @param[in]  ctx       The context pointer supplied at subscribe time
 */
typedef void (*app_event_handler_t)(int event_id, void *ctx);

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
 *         in subscription order, on the dispatch task.
 *
 * @param[in]  id       Topic to subscribe to (0 < id < APP_EVT_MAX)
 * @param[in]  handler  Callback; must be non-NULL and non-blocking
 * @param[in]  ctx      Opaque context passed back to the handler
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   If id is out of range or handler is NULL
 *       - APP_ERR_REGISTRY_FULL  If the subscriber table is full
 */
esp_err_t app_event_subscribe(app_event_id_t id, app_event_handler_t handler, void *ctx);

/**
 * @brief  Post a topic to the bus (non-blocking)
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
 * @brief  Run the event-dispatch loop on the calling task
 *
 * @note   Blocks forever, delivering events to handlers. Intended to be the
 *         last call in app_main's control task.
 */
void app_event_run(void);

#ifdef __cplusplus
}
#endif
