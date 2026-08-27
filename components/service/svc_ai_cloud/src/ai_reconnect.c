/*
 * Auto-reconnect consumer. Backoff state lives on the event-pump task (no lock);
 * the esp_timer callback only posts a non-blocking connect event.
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

/* esp_timer task: post a connect request; on_cloud_connect debounces duplicates. */
static void backoff_timer_cb(void *arg)
{
    /* 定时到期后发布云端连接请求。 */
    (void)arg;
    app_event_post(APP_EVT_CLOUD_CONNECT);
}

/* Cancel any pending reschedule. Safe to call when the timer is not running. */
static void backoff_cancel(void)
{
    /* 取消待执行的重连调度。 */
    if (s_backoff_timer != NULL) {
        esp_timer_stop(s_backoff_timer);
    }
}

/* Schedule the next reconnect attempt, then grow the backoff for the one after. */
static void backoff_schedule(void)
{
    /* 使用当前退避值调度下次重连。 */
    if (s_backoff_timer == NULL) {
        return;
    }

    /* 以当前延迟重启定时器，丢弃已有触发。 */
    esp_timer_stop(s_backoff_timer);
    esp_err_t err = esp_timer_start_once(s_backoff_timer, (uint64_t)s_backoff_ms * 1000);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "backoff start failed: %s", esp_err_to_name(err));
        return;
    }
    joyinside_log_warn(TAG, "AI cloud down; reconnect in %u ms", (unsigned)s_backoff_ms);

    /* 指数增长后续延迟并限制上限。 */
    s_backoff_ms *= 2;
    if (s_backoff_ms > AI_RECONNECT_MAX_MS) {
        s_backoff_ms = AI_RECONNECT_MAX_MS;
    }
}

/* Event-pump task. DISCONNECTED and ERROR share the reconnect path. */
static void on_cloud_down(const app_event_t *evt, void *ctx)
{
    /* 忽略主动关闭或已调度的重复断连事件。 */
    (void)evt;
    (void)ctx;

    if (s_suppress) {
        joyinside_log_warn(TAG, "AI cloud down but reconnect suppressed (deliberate close)");
        return;
    }
    /* 每次掉线会同时收到错误和断开事件，避免重复调度。 */
    if (s_backoff_timer != NULL && esp_timer_is_active(s_backoff_timer)) {
        return;
    }
    backoff_schedule();
}

/* Event-pump task. Link is up: reset backoff and drop any pending reschedule. */
static void on_cloud_connected(const app_event_t *evt, void *ctx)
{
    /* 连接成功后取消调度并重置退避。 */
    (void)evt;
    (void)ctx;

    backoff_cancel();
    s_backoff_ms = AI_RECONNECT_BASE_MS;
}

void ai_reconnect_suppress(bool suppress)
{
    /* 设置重连抑制状态并按需取消调度。 */
    s_suppress = suppress;
    if (suppress) {
        backoff_cancel();
    }
}

bool ai_reconnect_is_pending(void)
{
    /* 查询是否存在待执行重连。 */
    return s_backoff_timer != NULL && esp_timer_is_active(s_backoff_timer);
}

esp_err_t ai_reconnect_init(void)
{
    /* 创建单次退避定时器。 */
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

    /* 订阅云端链路状态并在失败时清理定时器。 */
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
