#include "svc_iot_cloud.h"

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
#include "ota.h"

static const char *TAG = "svc_iot_cloud";

static volatile bool s_connecting;

/* Blocking connect worker: activate the device certificate (if needed) then
   bring up the xcp_client. Runs off the event-pump task because both steps
   block (HTTPS cert activation, NVS reads, TLS-capable client creation). */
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
    /* On success the xcp_client owns its worker thread + reconnect loop; link
       state now flows from iot_connect_cb as APP_EVT_IOT_CLOUD_* events. */

done:
    s_connecting = false;
    vTaskDelete(NULL);
}

static void on_cloud_connect(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    /* APP_EVT_CLOUD_CONNECT is shared: app_system posts it once after NET_READY,
       but the AI-cloud reconnect scheduler re-posts it on every AI link drop.
       Debounce so those repeats never spawn a duplicate connect or a second
       xcp_client. s_connecting covers the worker's lifetime; iot_cloud_is_started
       covers from a successful start onward (the client then self-reconnects, so
       it stays "started" for the rest of the boot). This handler runs on the
       single event-pump task, so the flag needs no lock. */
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

static esp_err_t svc_iot_cloud_init(void *ctx)
{
    esp_err_t err = app_event_subscribe(APP_EVT_CLOUD_CONNECT, on_cloud_connect, ctx);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_CLOUD_CONNECT: %s", esp_err_to_name(err));
        return err;
    }
    /* Create the notify-all poll timer and register the object-model uplink
       handler with svc_at_uart (dependency-injection seam). */
    iot_spec_init();
    /* Wire the OTA line: register the US673 CIAS OTA inbound-frame handler with
       drv_us673, and hand joyinside_ota the US673-push callback so a combined
       network OTA continues into the US673 chip after the ESP32 image lands. */
    iot_us673_ota_init();
    ota_register_us673_ota(iot_us673_ota_start);
    /* Wire the external-host (MCU) XMODEM OTA bridge: register the READ_OTA_START
       host handler with svc_at_uart and the XMODEM completion callback with
       drv_at_uart, so a non-combined firmware push streams to the host and its
       result is reported to the cloud. */
    iot_xmodem_ota_init();
    /* Start the device-timer worker and restore persisted alarms from NVS. */
    iot_timer_init();
    joyinside_log_info(TAG, "Init 'svc_iot_cloud': xcp_client control link wired");
    return ESP_OK;
}

static const app_service_t s_service = {
    .name = "svc_iot_cloud",
    .init = svc_iot_cloud_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

const app_service_t *svc_iot_cloud_service(void)
{
    return &s_service;
}
