#include "svc_at_uart.h"

#include <stdint.h>
#include <string.h>

#include "joyinside_log.h"

#include "app_event.h"
#include "drv_at_uart.h"
#include "at_commands.h"
#include "at_factory.h"

static const char *TAG = "svc_at_uart";

/* Object-model uplink command ids (module <- MCU host). These carry variable
   binary payloads and need the xcp_client handle to forward to the cloud, so
   they are routed to a handler registered by svc_iot_cloud rather than handled
   in the local command table. */
#define AT_CMD_PROP_CHANGE_REPORT    0x0301
#define AT_CMD_EVENT_TRIGGER_REPORT  0x0302
#define AT_CMD_PROP_NOTIFY_REPORT    0x0303

/* READ_OTA_START (host -> module): request the pending MCU firmware image. Needs
   the stored OTA params + the XMODEM transport, both owned by svc_iot_cloud, so
   it is routed to a registered handler rather than the local command table. */
#define AT_CMD_READ_OTA_START        0x0802

/* Dialogue / audio-linkage inbound REQ ids (module -> us). Routed to the handler
   registered by svc_ai_cloud (it owns the dialog session state). */
#define AT_CMD_DIALOGUE_STATUS_REQ   0x0405
#define AT_CMD_AUDIO_INTERUPTION_REQ 0x0406
#define AT_CMD_MIC_ENABLE_REQ        0x0409
#define AT_CMD_AUDIO_STOP_REQ        0x040a
#define AT_CMD_TTS_ENABLE_REQ        0x040b
#define AT_CMD_TEXT2SPEECH_REQ       0x040E

/* Outbound proactive-notify ids (device -> module). Fire-and-forget raw frames
   (no rsp_cb) — see the RESET_NOTIFY note in app_system.c / batch-4 TIMER_SWITCH. */
#define AT_CMD_TIME_SYNC             0x0106
#define AT_CMD_MODEL_STATUS_CHANGE   0x0107
#define AT_CMD_VOL_CHANGE_NOTIFY     0x040D
#define AT_CMD_AUDIO_ENABLE_NOTIFY   0x040c

static at_uart_async_cb_t s_spec_cb;
static void              *s_spec_ctx;
static at_uart_async_cb_t s_ota_cb;
static void              *s_ota_ctx;
static at_uart_async_cb_t s_dialogue_cb;
static void              *s_dialogue_ctx;

void svc_at_uart_set_spec_handler(at_uart_async_cb_t cb, void *ctx)
{
    s_spec_cb = cb;
    s_spec_ctx = ctx;
}

void svc_at_uart_set_ota_handler(at_uart_async_cb_t cb, void *ctx)
{
    s_ota_cb = cb;
    s_ota_ctx = ctx;
}

void svc_at_uart_set_dialogue_handler(at_uart_async_cb_t cb, void *ctx)
{
    s_dialogue_cb = cb;
    s_dialogue_ctx = ctx;
}

void svc_at_uart_set_factory_ops(const svc_at_uart_factory_ops_t *ops, void *ctx)
{
    at_factory_set_ops(ops, ctx);
}

static bool is_dialogue_cmd(uint16_t action_id)
{
    switch (action_id) {
    case AT_CMD_DIALOGUE_STATUS_REQ:
    case AT_CMD_AUDIO_INTERUPTION_REQ:
    case AT_CMD_MIC_ENABLE_REQ:
    case AT_CMD_AUDIO_STOP_REQ:
    case AT_CMD_TTS_ENABLE_REQ:
    case AT_CMD_TEXT2SPEECH_REQ:
        return true;
    default:
        return false;
    }
}

static void on_at_command(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx)
{
    (void)ctx;
    if (s_spec_cb != NULL &&
        (action_id == AT_CMD_PROP_CHANGE_REPORT ||
         action_id == AT_CMD_EVENT_TRIGGER_REPORT ||
         action_id == AT_CMD_PROP_NOTIFY_REPORT)) {
        s_spec_cb(action_id, payload, len, s_spec_ctx);
        return;
    }
    if (s_ota_cb != NULL && action_id == AT_CMD_READ_OTA_START) {
        s_ota_cb(action_id, payload, len, s_ota_ctx);
        return;
    }
    if (s_dialogue_cb != NULL && is_dialogue_cmd(action_id)) {
        s_dialogue_cb(action_id, payload, len, s_dialogue_ctx);
        return;
    }
    /* Factory / production-line page (0x0Fxx): Wi-Fi test + US673 audio/bridge. */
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
