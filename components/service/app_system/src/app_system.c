#include "app_system.h"
#include "app_event.h"
#include "svc_dev_info.h"
#include "drv_us673.h"
#include "drv_at_uart.h"

#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"

#include "joyinside_log.h"
#include "esp_system.h"
#include "esp_sleep.h"
#include "driver/rtc_io.h"

#define FACTORY_RESET_PROMPT_MS  1500   /* Hold for reset.mp3 to reach US673 before we cut power on restart */

/* Deep-sleep wake source: a tap that pulls IO2 to GND wakes the chip via EXT1.
   Wake from deep sleep is a full reset (the boot path re-powers US673 in
   drv_us673_init). IO2 idles high on an internal RTC pull-up, so ANY_LOW fires
   only on the tap, not the instant we sleep. */
#define SLEEP_WAKE_GPIO  GPIO_NUM_2

/* NTP time gate: cloud connect must wait for a synchronised wall clock so the
   AI-cloud auth signature's accessTimestamp isn't 1970 (NTP is async — sntp_init
   returns before the first sync, and gettimeofday reads ~0 until then, which
   the server rejects as a stale/invalid timestamp -> botid provisioning fails
   and the AI link only comes up once a reconnect retry happens to land after a
   sync). The legacy firmware gated this with a TIMESTAMP_LIMIT check; we gate
   on APP_EVT_NTP_SYNCED instead, with a one-shot fallback so a network where
   NTP never resolves still connects (best-effort) instead of hanging forever. */
#define NTP_GATE_TIMEOUT_MS  15000

/* Sanity floor for the wall clock: rejects a bogus sync that would set the
   clock back to ~1970 (e.g. a misbehaving/compromised NTP reply). Matches the
   legacy TIMESTAMP_LIMIT (2025-06-18). If a sync lands below this we do NOT
   mark ntp_synced and do NOT release the gate — the timeout fallback still
   fires so we don't hang, but we avoid stamping auth with a junk timestamp
   on a reconnect that sees ntp_synced already true. */
#define WALL_CLOCK_FLOOR_SEC  1750219200ULL

typedef struct {
    app_sys_state_t state;
    bool            first_boot;
    /* NTP time gate: set when NET_READY arrives and cleared when CLOUD_CONNECT is
       finally released (by NTP_SYNCED or the timeout fallback). Ensures the cloud
       connect fires exactly once per net-ready round even if both NTP_SYNCED and
       the timeout land. Lives on the single event-pump task (the timeout callback
       only does a non-blocking post, so it never touches this field directly). */
    bool            ntp_gate_armed;
    bool            ntp_synced;          /* set on NTP_SYNCED so a late NET_READY skips the wait */
    /* Cloud-connectivity tracking: CLOUD_CONNECTED is reachable from EITHER
       cloud (AI dialog WS or xiot control link), 1:1 with the legacy state
       machine where xiot_cloud_connected/disconnected drove set_system_status
       (temp_code/main/main.c). Both flags are touched only on the single
       event-pump task, so no lock is needed. */
    bool            ai_cloud_up;
    bool            iot_cloud_up;
    esp_timer_handle_t ntp_gate_timer;
    void           (*reset_notify)(void);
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
        /* Announce the change so svc_at_uart can push MODEL_STATUS_CHANGE to the module. */
        uint8_t state = (uint8_t)c->state;
        app_event_post_data(APP_EVT_SYS_STATE_CHANGED, &state, sizeof(state));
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

/* Release the cloud-connect gate: posts CLOUD_CONNECT exactly once per
   net-ready round. Called from on_ntp_synced (event-pump task) and the
   timeout callback (esp_timer task). ntp_gate_armed's read-check-set is
   not atomic, so a benign race exists: if NTP syncs at ~14.9s, both paths
   can see it true and post CLOUD_CONNECT twice. This is harmless ONLY
   because the downstream consumers debounce on the single event-pump task
   (ai_cloud: ai_ws_client_is_active()||s_connecting at ai_cloud.c;
   iot_service: iot_cloud_is_started()||s_connecting at iot_service.c;
   all handlers run serialized in app_event_run's one-consumer loop). If any
   of those debounces is ever removed, this guard must become locked. */
static void release_cloud_connect(app_system_ctx_t *c)
{
    if (!c->ntp_gate_armed) {
        return;
    }
    c->ntp_gate_armed = false;
    if (c->ntp_gate_timer) {
        esp_timer_stop(c->ntp_gate_timer);
    }
    joyinside_log_info(TAG, "NTP gate: releasing cloud connect");
    app_event_post(APP_EVT_CLOUD_CONNECT);
}

/* esp_timer task: only unblock the gate. Non-blocking by design (lesson #15:
   never do blocking work on the esp_timer task). Falls back to a best-effort
   connect when NTP never syncs (e.g. ntp4.aliyun.com unreachable), so the
   device still comes up instead of hanging forever — a strictness the legacy
   TIMESTAMP_LIMIT gate lacked (it would stall permanently on a dead NTP). */
static void on_ntp_gate_timeout(void *arg)
{
    app_system_ctx_t *c = (app_system_ctx_t *)arg;
    joyinside_log_warn(TAG, "NTP gate: sync timeout, releasing cloud connect (best-effort)");
    release_cloud_connect(c);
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
    /* Arm the NTP time gate: hold cloud connect until APP_EVT_NTP_SYNCED lands
       (wall clock valid -> auth accessTimestamp valid), with a one-shot timeout
       fallback. SNTP was just started by svc_wifi on this same GOT_IP and is
       still mid-first-sync, so posting CLOUD_CONNECT now would sign the botid
       request with a 1970 timestamp. If NTP already synced (race: NTP_SYNCED
       arrived before NET_READY — possible on a re-associate where esp_sntp_restart
       completes fast), skip the wait and release immediately. */
    if (c->ntp_synced) {
        joyinside_log_info(TAG, "NTP gate: already synced, releasing cloud connect");
        app_event_post(APP_EVT_CLOUD_CONNECT);
        return;
    }
    c->ntp_gate_armed = true;
    if (c->ntp_gate_timer &&
        esp_timer_start_once(c->ntp_gate_timer, NTP_GATE_TIMEOUT_MS * 1000) != ESP_OK) {
        joyinside_log_warn(TAG, "NTP gate: failed to arm timeout, releasing now");
        release_cloud_connect(c);
    }
}

static void on_ntp_synced(const app_event_t *evt, void *ctx)
{
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    uint64_t now = 0;
    const void *payload = app_event_payload(evt);
    if (evt->len != sizeof(now) || payload == NULL) {
        joyinside_log_warn(TAG, "NTP gate: sync event missing payload, ignoring");
        return;
    }
    memcpy(&now, payload, sizeof(now));
    if (now < WALL_CLOCK_FLOOR_SEC) {
        joyinside_log_warn(TAG, "NTP gate: synced time %llu looks bogus, ignoring",
                           (unsigned long long)now);
        return;
    }
    /* Record the sync so a later on_net_ready (NTP raced ahead of GOT_IP) can
       release immediately instead of waiting out the timeout. Then release the
       gate if it's currently armed (the normal path: NTP syncs after GOT_IP). */
    c->ntp_synced = true;
    release_cloud_connect(c);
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

/* Raise the state to CLOUD_CONNECTED when a cloud link comes up. Only from
   WIFI_READY / CLOUD_NOT_CONNECTED: never lift a lower (unprovisioned / no-Wi-Fi)
   state — a late cloud event must not paper over a missing Wi-Fi. */
static void sys_cloud_lift(app_system_ctx_t *c)
{
    if (c->state == APP_SYS_WIFI_READY || c->state == APP_SYS_CLOUD_NOT_CONNECTED) {
        sys_set_state(c, APP_SYS_CLOUD_CONNECTED);
    }
}

/* Fall back to WIFI_READY only when BOTH clouds are down, so a late AI-cloud
   error can never knock a still-connected xiot link out of CLOUD_CONNECTED
   (and vice versa). The reconnect consumers schedule their own retries. */
static void sys_cloud_lower(app_system_ctx_t *c)
{
    if (!c->ai_cloud_up && !c->iot_cloud_up &&
        (c->state == APP_SYS_CLOUD_CONNECTED || c->state == APP_SYS_CLOUD_NOT_CONNECTED)) {
        sys_set_state(c, APP_SYS_WIFI_READY);
    }
}

static void on_ai_cloud_connected(const app_event_t *evt, void *ctx)
{
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    c->ai_cloud_up = true;
    sys_cloud_lift(c);
}

static void on_ai_cloud_down(const app_event_t *evt, void *ctx)
{
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    /* AI cloud dropped or errored: remember it is down and re-evaluate. */
    c->ai_cloud_up = false;
    sys_cloud_lower(c);
}

static void on_iot_cloud_connected(const app_event_t *evt, void *ctx)
{
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    c->iot_cloud_up = true;
    sys_cloud_lift(c);
}

static void on_iot_cloud_disconnected(const app_event_t *evt, void *ctx)
{
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    c->iot_cloud_up = false;
    sys_cloud_lower(c);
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
       The AT owner registers this synchronous seam so app_system does not own any
       AT command ids. No-op if svc_at_uart is not wired. */
    if (s_sys.reset_notify) {
        s_sys.reset_notify();
    }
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

static void on_sleep(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;
    joyinside_log_warn(TAG, "Sleep: entering deep sleep, wake by IO%d tap", SLEEP_WAKE_GPIO);
    /* The SLEEP response was just posted from the AT dispatch task; make sure it
       has fully left the wire before we stop the UART clock, or the module sees a
       truncated frame. */
    drv_at_uart_flush_tx();
    /* Cut US673 power. drv_us673_power_off() latches its enable pin through deep
       sleep (gpio_hold_en + gpio_deep_sleep_hold_en), so it stays off while we
       sleep and is re-powered by drv_us673_init on the wake reset. */
    drv_us673_power_off();
    /* Arm the wake source: a tap pulling IO2 low fires EXT1. Idle the pin high on
       the RTC pull-up so we don't wake ourselves the moment we sleep. The pull-up
       lives in the RTC_PERIPH power domain, which deep sleep would otherwise cut
       (leaving IO2 floating -> spurious/no wake); pin it on. Drop the pd_config if
       the board carries an external pull-up on IO2. */
    esp_sleep_enable_ext1_wakeup_io(1ULL << SLEEP_WAKE_GPIO, ESP_EXT1_WAKEUP_ANY_LOW);
    rtc_gpio_pullup_en(SLEEP_WAKE_GPIO);
    rtc_gpio_pulldown_dis(SLEEP_WAKE_GPIO);
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
    esp_deep_sleep_start();  /* does not return */
}

static esp_err_t app_system_init(void *ctx)
{
    app_event_subscribe(APP_EVT_INFO_CHECK, on_info_check, ctx);
    app_event_subscribe(APP_EVT_WIFI_CONNECT_START, on_wifi_connect_start, ctx);
    app_event_subscribe(APP_EVT_BLE_START, on_ble_start, ctx);
    app_event_subscribe(APP_EVT_NET_READY, on_net_ready, ctx);
    app_event_subscribe(APP_EVT_NTP_SYNCED, on_ntp_synced, ctx);
    app_event_subscribe(APP_EVT_CLOUD_CONNECT, on_cloud_connect, ctx);
    app_event_subscribe(APP_EVT_AI_CLOUD_CONNECTED, on_ai_cloud_connected, ctx);
    app_event_subscribe(APP_EVT_AI_CLOUD_DISCONNECTED, on_ai_cloud_down, ctx);
    app_event_subscribe(APP_EVT_AI_CLOUD_ERROR, on_ai_cloud_down, ctx);
    app_event_subscribe(APP_EVT_IOT_CLOUD_CONNECTED, on_iot_cloud_connected, ctx);
    app_event_subscribe(APP_EVT_IOT_CLOUD_DISCONNECTED, on_iot_cloud_disconnected, ctx);
    app_event_subscribe(APP_EVT_WAKEUP, on_wakeup, ctx);
    app_event_subscribe(APP_EVT_REBOOT, on_reboot, ctx);
    app_event_subscribe(APP_EVT_FACTORY_RESET, on_factory_reset, ctx);
    app_event_subscribe(APP_EVT_SLEEP, on_sleep, ctx);

    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    const esp_timer_create_args_t args = {
        .callback = on_ntp_gate_timeout,
        .arg      = c,
        .dispatch_method = ESP_TIMER_TASK,
        .name     = "ntp_gate",
    };
    esp_err_t err = esp_timer_create(&args, &c->ntp_gate_timer);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to create NTP gate timer: %s", esp_err_to_name(err));
        /* Non-fatal: on_net_ready checks the handle and falls back to an
           immediate release, so a missing timer never blocks the cloud connect. */
        c->ntp_gate_timer = NULL;
    }
    joyinside_log_info(TAG, "Init 'app_system': state machine subscribed (NTP gate on)");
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

void app_system_set_reset_notify(void (*notify)(void))
{
    s_sys.reset_notify = notify;
}
