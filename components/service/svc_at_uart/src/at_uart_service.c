#include "at_uart_service.h"
#include "at_cmd_ids.h"

#include <stdint.h>
#include <string.h>

#include "joyinside_log.h"

#include "app_event.h"
#include "app_system.h"
#include "drv_at_uart.h"
#include "at_commands.h"
#include "at_factory.h"

static const char *TAG = "svc_at_uart";

void svc_at_uart_set_spec_handler(at_uart_async_cb_t cb, void *ctx)
{
    at_commands_set_spec_handler(cb, ctx);
}

void svc_at_uart_set_ota_handler(at_uart_async_cb_t cb, void *ctx)
{
    at_commands_set_ota_handler(cb, ctx);
}

void svc_at_uart_set_dialogue_handler(at_uart_async_cb_t cb, void *ctx)
{
    at_commands_set_dialogue_handler(cb, ctx);
}

void svc_at_uart_set_factory_ops(const svc_at_uart_factory_ops_t *ops, void *ctx)
{
    at_factory_set_ops(ops, ctx);
}

static void on_at_command(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx)
{
    (void)ctx;
    if ((action_id & 0xFF00) == 0x0F00) {
        at_factory_dispatch(action_id, payload, len);
        return;
    }
    at_commands_dispatch(action_id, payload, len);
}

/* ── Proactive notify (device -> module), driven by app_event topics ──────────
   Each runs on the event-pump task; raw_send only enqueues, so these stay
   non-blocking as event handlers must. */

static void on_sys_state_changed(const app_event_t *evt, void *ctx)
{
    (void)ctx;
    uint8_t st = 0;
    const void *payload = app_event_payload(evt);
    if (evt->len != sizeof(st) || payload == NULL) {
        joyinside_log_warn(TAG, "System state changed: missing payload");
        return;
    }
    memcpy(&st, payload, sizeof(st));
    drv_at_uart_raw_send(AT_CMD_MODEL_STATUS_CHANGE, &st, 1);
}

static void on_ntp_synced(const app_event_t *evt, void *ctx)
{
    (void)ctx;
    uint64_t t = 0;
    const void *payload = app_event_payload(evt);
    if (evt->len != sizeof(t) || payload == NULL) {
        joyinside_log_warn(TAG, "NTP synced: missing payload");
        return;
    }
    memcpy(&t, payload, sizeof(t));
    uint32_t seconds = (uint32_t)t;
    uint8_t buf[4] = {
        (uint8_t)((seconds >> 24) & 0xFF), (uint8_t)((seconds >> 16) & 0xFF),
        (uint8_t)((seconds >> 8) & 0xFF),  (uint8_t)(seconds & 0xFF),
    };
    drv_at_uart_raw_send(AT_CMD_TIME_SYNC, buf, sizeof(buf));
}

static void on_volume_changed(const app_event_t *evt, void *ctx)
{
    (void)ctx;
    int vol = 0;
    const void *payload = app_event_payload(evt);
    if (evt->len != sizeof(vol) || payload == NULL) {
        joyinside_log_warn(TAG, "Volume changed: missing payload");
        return;
    }
    memcpy(&vol, payload, sizeof(vol));
    uint8_t v = (uint8_t)vol;
    drv_at_uart_raw_send(AT_CMD_VOL_CHANGE_NOTIFY, &v, 1);
}

static void on_audio_enable_changed(const app_event_t *evt, void *ctx)
{
    (void)ctx;
    uint8_t en = 0;
    const void *payload = app_event_payload(evt);
    if (evt->len != sizeof(en) || payload == NULL) {
        joyinside_log_warn(TAG, "Audio enable changed: missing payload");
        return;
    }
    memcpy(&en, payload, sizeof(en));
    drv_at_uart_raw_send(AT_CMD_AUDIO_ENABLE_NOTIFY, &en, 1);
}

static void on_reset_notify(void)
{
    (void)drv_at_uart_raw_send(AT_CMD_RESET_NOTIFY_REQ, NULL, 0);
}

static esp_err_t svc_at_uart_init(void *ctx)
{
    (void)ctx;
    drv_at_uart_config_t cfg = {
        .async_cb = on_at_command,
    };
    esp_err_t err = drv_at_uart_init(&cfg);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Init failed: drv_at_uart_init returned %s", esp_err_to_name(err));
        return err;
    }

    app_system_set_reset_notify(on_reset_notify);

    /* Subscribe the proactive-notify topics owned elsewhere but reported over AT. */
    app_event_subscribe(APP_EVT_SYS_STATE_CHANGED, on_sys_state_changed, NULL);
    app_event_subscribe(APP_EVT_NTP_SYNCED, on_ntp_synced, NULL);
    app_event_subscribe(APP_EVT_VOLUME_CHANGED, on_volume_changed, NULL);
    app_event_subscribe(APP_EVT_AUDIO_ENABLE_CHANGED, on_audio_enable_changed, NULL);

    joyinside_log_info(TAG, "Init 'svc_at_uart': control-plane UART up");
    return ESP_OK;
}

static const app_service_t s_service = {
    .name = "svc_at_uart",
    .init = svc_at_uart_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

const app_service_t *svc_at_uart_service(void)
{
    return &s_service;
}
