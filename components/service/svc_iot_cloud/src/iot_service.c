#include "iot_service.h"

#include <stdbool.h>

#include "joyinside_log.h"

#include "app_event.h"
#include "app_task.h"
#include "app_task_prio.h"
#include "iot_provision.h"
#include "iot_cloud.h"
#include "iot_spec.h"
#include "iot_timer.h"
#include "iot_us673_ota.h"
#include "iot_xmodem_ota.h"
#include "joyinside_ota.h"

static const char *TAG = "iot_service";

static volatile bool s_connecting;

/* Blocking connect worker (off the event-pump task): activate the cert, then start the client. */
static void connect_task(void *arg)
{
    (void)arg;

    if (iot_provision_ensure_cert() != ESP_OK) {
        joyinside_log_warn(TAG, "xiot cert not available; control cloud connect skipped");
        goto done;
    }

    if (iot_cloud_start() != ESP_OK) {
        joyinside_log_warn(TAG, "xiot control cloud start failed");
    }
    /* After start, link state flows from iot_connect_cb as APP_EVT_IOT_CLOUD_* events. */

done:
    s_connecting = false;
    vTaskDelete(NULL);
}

static void on_cloud_connect(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    /* Debounce the shared APP_EVT_CLOUD_CONNECT (re-posted on AI link drops) so
       repeats never spawn a duplicate client. Single event-pump task: no lock. */
    if (iot_cloud_is_started() || s_connecting) {
        joyinside_log_warn(TAG, "xiot cloud connect ignored: already started/connecting");
        return;
    }
    s_connecting = true;

    const app_task_spec_t spec = {
        .name        = "iot_conn",
        .fn          = connect_task,
        .stack_bytes = APP_TASK_STACK_IOT_CONNECT,
        .priority    = APP_TASK_PRIO_IOT_CONNECT,
        .core_id     = APP_TASK_CORE_ANY,
        .caps        = 0,
    };
    if (app_task_create(&spec, NULL, NULL) != ESP_OK) {
        joyinside_log_err(TAG, "Failed to spawn xiot cloud connect task");
        s_connecting = false;
    }
}

static esp_err_t iot_service_init(void *ctx)
{
    esp_err_t err = app_event_subscribe(APP_EVT_CLOUD_CONNECT, on_cloud_connect, ctx);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_CLOUD_CONNECT: %s", esp_err_to_name(err));
        return err;
    }
    /* Register the object-model uplink handler with svc_at_uart. */
    iot_spec_init();
    /* Register the US673 CIAS OTA handler and hand joyinside_ota the US673-push callback. */
    iot_us673_ota_init();
    joyinside_ota_register_us673_ota(iot_us673_ota_start);
    /* Register the external-host XMODEM OTA bridge (READ_OTA_START + completion). */
    iot_xmodem_ota_init();
    /* Start the device-timer worker and restore persisted alarms from NVS. */
    iot_timer_init();
    joyinside_log_info(TAG, "Init 'iot_service': xcp_client control link wired");
    return ESP_OK;
}

static const app_service_t s_service = {
    .name = "iot_service",
    .init = iot_service_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

const app_service_t *iot_service(void)
{
    return &s_service;
}
