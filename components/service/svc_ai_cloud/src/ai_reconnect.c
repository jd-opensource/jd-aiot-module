/*
 * ai_reconnect.c — AI dialog WebSocket auto-reconnect consumer.
 *
 * See ai_reconnect.h. All backoff state lives on the single event-pump task
 * (the three subscribed handlers), so it needs no lock. The private esp_timer
 * (self-locking) fires on the shared esp_timer task; its callback only does a
 * non-blocking app_event_post (lesson #15: never do blocking work there).
 */

#include "ai_reconnect.h"

#include <stdbool.h>

#include "joyinside_log.h"
#include "esp_timer.h"

#include "app_event.h"

static const char *TAG = "ai_reconnect";

/* Exponential backoff: base 2s, doubling, capped at 60s. */
#define AI_RECONNECT_BASE_MS  (2 * 1000)
#define AI_RECONNECT_MAX_MS   (60 * 1000)

static esp_timer_handle_t s_backoff_timer;      /* one-shot; module-private */
static uint32_t s_backoff_ms = AI_RECONNECT_BASE_MS;  /* next delay to use */
static volatile bool s_suppress;                /* deliberate-close flag */

/* esp_timer task context: only post the (non-blocking) connect request. The
   existing on_cloud_connect debounces via ai_ws_client_is_active()||s_connecting,
   so this never starts a duplicate connect. */
static void backoff_timer_cb(void *arg)
{
    (void)arg;
    app_event_post(APP_EVT_CLOUD_CONNECT);
}

/* Cancel any pending reschedule. Safe to call when the timer is not running. */
static void backoff_cancel(void)
{
    if (s_backoff_timer != NULL) {
        esp_timer_stop(s_backoff_timer);
    }
}

/* Schedule the next reconnect attempt, then grow the backoff for the one after. */
static void backoff_schedule(void)
{
    if (s_backoff_timer == NULL) {
        return;
    }

    /* Restart from the current delay; drop any already-pending fire. */
    esp_timer_stop(s_backoff_timer);
    esp_err_t err = esp_timer_start_once(s_backoff_timer, (uint64_t)s_backoff_ms * 1000);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "backoff start failed: %s", esp_err_to_name(err));
        return;
    }
    joyinside_log_warn(TAG, "AI cloud down; reconnect in %u ms", (unsigned)s_backoff_ms);

    s_backoff_ms *= 2;
    if (s_backoff_ms > AI_RECONNECT_MAX_MS) {
        s_backoff_ms = AI_RECONNECT_MAX_MS;
    }
}

/* Event-pump task. DISCONNECTED and ERROR share the reconnect path. */
static void on_cloud_down(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    if (s_suppress) {
        joyinside_log_warn(TAG, "AI cloud down but reconnect suppressed (deliberate close)");
        return;
    }
    /* One physical disconnect makes esp_websocket_client post ERROR *and*
       DISCONNECTED; both land here. If a reconnect is already scheduled for this
       down-cycle, don't reschedule — that would advance the backoff twice. */
    if (s_backoff_timer != NULL && esp_timer_is_active(s_backoff_timer)) {
        return;
    }
    backoff_schedule();
}

/* Event-pump task. Link is up: reset backoff and drop any pending reschedule. */
static void on_cloud_connected(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    backoff_cancel();
    s_backoff_ms = AI_RECONNECT_BASE_MS;
}

void ai_reconnect_suppress(bool suppress)
{
    s_suppress = suppress;
    if (suppress) {
        backoff_cancel();
    }
}

bool ai_reconnect_is_pending(void)
{
    return s_backoff_timer != NULL && esp_timer_is_active(s_backoff_timer);
}

esp_err_t ai_reconnect_init(void)
{
    const esp_timer_create_args_t args = {
        .callback = backoff_timer_cb,
        .arg      = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name     = "ai_reconn",
    };
    esp_err_t err = esp_timer_create(&args, &s_backoff_timer);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to create backoff timer: %s", esp_err_to_name(err));
        return err;
    }

    err = app_event_subscribe(APP_EVT_AI_CLOUD_DISCONNECTED, on_cloud_down, NULL);
    if (err != ESP_OK) {
        goto sub_fail;
    }
    err = app_event_subscribe(APP_EVT_AI_CLOUD_ERROR, on_cloud_down, NULL);
    if (err != ESP_OK) {
        goto sub_fail;
    }
    err = app_event_subscribe(APP_EVT_AI_CLOUD_CONNECTED, on_cloud_connected, NULL);
    if (err != ESP_OK) {
        goto sub_fail;
    }

    joyinside_log_info(TAG, "Init 'ai_reconnect': backoff %d..%d ms",
             AI_RECONNECT_BASE_MS, AI_RECONNECT_MAX_MS);
    return ESP_OK;

sub_fail:
    joyinside_log_err(TAG, "Failed to subscribe AI cloud link-state topic: %s", esp_err_to_name(err));
    esp_timer_delete(s_backoff_timer);
    s_backoff_timer = NULL;
    return err;
}
