#include "app_system.h"
#include "app_event.h"
#include "svc_dev_info.h"
#include "drv_us673.h"
#include "drv_at_uart.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "joyinside_log.h"
#include "esp_system.h"

#define FACTORY_RESET_PROMPT_MS  1500   /* Hold for reset.mp3 to reach US673 before we cut power on restart */

/* Control-plane notify to the module/MCU (device -> host). RESET_NOTIFY announces
   an imminent factory reset; the module status change is reported on every state
   transition. Both are fire-and-forget raw frames (no rsp_cb) — like TIMER_SWITCH
   (batch 4), they must not hold the AT link waiting for a response and stay safe
   during an XMODEM-exclusive window. */
#define AT_CMD_RESET_NOTIFY_REQ  0x010a

typedef struct {
    app_sys_state_t state;
    bool            first_boot;
    /* DI seam: registered by svc_ai_cloud so factory reset can synchronously
       tear down the cloud/audiobook producers before the reset prompt takes the
       US673 play channel (prevents the 0x020d storm from a still-alive book
       download colliding with the prompt). NULL until svc_ai_cloud wires it. */
    void           (*reset_teardown)(void);
} app_system_ctx_t;

static const char *TAG = "app_system";
static app_system_ctx_t s_sys = {
    .state = APP_SYS_UNKNOWN,
    /* first_boot gates the one-shot "net connected" prompt: set true only when
       we enter BLE provisioning (on_ble_start), cleared the first time Wi-Fi
       comes up after that. A normal boot with stored creds never sets it, so
       the prompt plays only after a fresh provisioning round — 1:1 with the
       legacy _global->fisrt flag. */
    .first_boot = false,
};

static void sys_set_state(app_system_ctx_t *c, app_sys_state_t next)
{
    if (c->state != next) {
        joyinside_log_info(TAG, "State: %d -> %d", (int)c->state, (int)next);
        c->state = next;
        /* Announce the change so svc_at_uart can push MODEL_STATUS_CHANGE to the
           module (payload-less bus; the subscriber reads app_system_get_state()). */
        app_event_post(APP_EVT_SYS_STATE_CHANGED);
    }
}

static void on_info_check(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;
    joyinside_log_info(TAG, "Info check: dispatched (svc_dev_info decides the branch)");
}

static void on_wifi_connect_start(const app_event_t *evt, void *ctx)
{
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    sys_set_state(c, APP_SYS_CONFIGED_NOT_WIFI);
    /* "wifi_connecting" prompt only after a fresh BLE provisioning round
       (legacy _global->fisrt gate in wifi_connect_start). first_boot is armed
       in on_ble_start and still true here; a normal boot with stored creds
       never sets it, so no chirp on routine reconnects. */
    if (c->first_boot) {
        (void)drv_us673_play_prompt("wifi_connecting.mp3");
    }
}

static void on_ble_start(const app_event_t *evt, void *ctx)
{
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    joyinside_log_info(TAG, "BLE start: entering provisioning (not yet implemented)");
    /* Arm the one-shot net-connect-success prompt: plays on the first NET_READY
       after this provisioning round (legacy fisrt=1 set in ble_config_start). */
    c->first_boot = true;
    sys_set_state(c, APP_SYS_NOT_CONFIG);
}

static void on_net_ready(const app_event_t *evt, void *ctx)
{
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    joyinside_log_info(TAG, "Net ready: IP acquired");
    sys_set_state(c, APP_SYS_WIFI_READY);
    /* First Wi-Fi-up after a BLE provisioning round: chirp "net connected" once,
       then drop the flag (legacy prepare_init_task fisrt check). */
    if (c->first_boot) {
        (void)drv_us673_play_prompt("net_connect_success.mp3");
        c->first_boot = false;
    }
    app_event_post(APP_EVT_CLOUD_CONNECT);
}

static void on_cloud_connect(const app_event_t *evt, void *ctx)
{
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    joyinside_log_info(TAG, "Cloud connect: requested");
    /* Phase 3+: svc_iot_cloud / svc_ai_cloud connect and post *_CONNECTED. */
    sys_set_state(c, APP_SYS_CLOUD_NOT_CONNECTED);
}

static void on_wakeup(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;
    joyinside_log_info(TAG, "Wakeup: US673 wake word");
    /* Phase 2+: drive the dialog/prompt path. */
}

static void on_ai_cloud_connected(const app_event_t *evt, void *ctx)
{
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    sys_set_state(c, APP_SYS_CLOUD_CONNECTED);
}

static void on_ai_cloud_down(const app_event_t *evt, void *ctx)
{
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    /* AI cloud dropped or errored: fall back to Wi-Fi-ready, but only from a
       higher (cloud) state — never elevate a lower state (e.g. Wi-Fi already dropped
       to CONFIGED_NOT_WIFI) back up when a late AI-error arrives after wifi-down.
       The reconnect consumer schedules the retry. */
    if (c->state > APP_SYS_WIFI_READY && c->state != APP_SYS_UNKNOWN) {
        sys_set_state(c, APP_SYS_WIFI_READY);
    }
}

static void on_reboot(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;
    joyinside_log_warn(TAG, "Reboot: restarting");
    esp_restart();
}

static void on_factory_reset(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;
    joyinside_log_warn(TAG, "Factory reset: clearing provisioning and restarting");
    /* Tell the module a reset is happening before we tear anything down (1:1 with
       the reference system_reset ordering: notify -> clear KV -> prompt -> reboot).
       Fire-and-forget raw frame; safe even if no MCU is attached. */
    (void)drv_at_uart_raw_send(AT_CMD_RESET_NOTIFY_REQ, NULL, 0);
    /* Synchronously stop the cloud/audiobook producers BEFORE the reset prompt
       takes the US673 play channel. Without this the still-alive ai_book download
       keeps writing MP3 into the shared ring and collides with reset.mp3 over the
       play channel -> US673 0x020d storm during the restart window. The event bus
       is async and this handler blocks until esp_restart(), so a reset-event
       subscriber would never be reached — hence the synchronous DI seam
       (app_system_set_reset_teardown), wired by svc_ai_cloud. No-op if unset. */
    if (s_sys.reset_teardown) {
        s_sys.reset_teardown();
    }
    /* Drop the provisioning identity so the next boot re-enters config mode
       (svc_dev_info's info-check finds no SSID -> posts BLE_START). Mirrors the
       legacy system_reset key set, including the device-timer table. */
    dev_info_del(KV_SSID);
    dev_info_del(KV_PSK);
    dev_info_del(KV_JOYINSIDE_BOTID);
    dev_info_del(KV_DEV_VOL);
    dev_info_del(KV_TIMER_CONFIG);
    (void)drv_us673_play_prompt("reset.mp3");
    vTaskDelay(pdMS_TO_TICKS(FACTORY_RESET_PROMPT_MS));
    esp_restart();
}

static esp_err_t app_system_init(void *ctx)
{
    app_event_subscribe(APP_EVT_INFO_CHECK, on_info_check, ctx);
    app_event_subscribe(APP_EVT_WIFI_CONNECT_START, on_wifi_connect_start, ctx);
    app_event_subscribe(APP_EVT_BLE_START, on_ble_start, ctx);
    app_event_subscribe(APP_EVT_NET_READY, on_net_ready, ctx);
    app_event_subscribe(APP_EVT_CLOUD_CONNECT, on_cloud_connect, ctx);
    app_event_subscribe(APP_EVT_AI_CLOUD_CONNECTED, on_ai_cloud_connected, ctx);
    app_event_subscribe(APP_EVT_AI_CLOUD_DISCONNECTED, on_ai_cloud_down, ctx);
    app_event_subscribe(APP_EVT_AI_CLOUD_ERROR, on_ai_cloud_down, ctx);
    app_event_subscribe(APP_EVT_WAKEUP, on_wakeup, ctx);
    app_event_subscribe(APP_EVT_REBOOT, on_reboot, ctx);
    app_event_subscribe(APP_EVT_FACTORY_RESET, on_factory_reset, ctx);
    joyinside_log_info(TAG, "Init 'app_system': state machine subscribed");
    return ESP_OK;
}

static esp_err_t app_system_start(void *ctx)
{
    (void)ctx;
    return app_event_post(APP_EVT_INFO_CHECK);
}

static const app_service_t s_service = {
    .name = "app_system",
    .init = app_system_init,
    .start = app_system_start,
    .stop = NULL,
    .deinit = NULL,
    .ctx = &s_sys,
};

const app_service_t *app_system_service(void)
{
    return &s_service;
}

app_sys_state_t app_system_get_state(void)
{
    return s_sys.state;
}

void app_system_set_reset_teardown(void (*teardown)(void))
{
    s_sys.reset_teardown = teardown;
}
