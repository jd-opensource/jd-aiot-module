/*
 * ai_chat_timer.c — dialog silence/timeout watchdog. See ai_chat_timer.h.
 *
 * 15s silence window (private esp_timer, self-locking); tick() re-arms from
 * WS task. On expiry the timer only notifies a low-priority worker (lesson
 * #15: no blocking WS/CIAS write on the esp_timer task); the worker reschedules
 * while US673 drains (lesson #4: keep the tail), force-ends a stuck session,
 * and exempts audiobooks (self-watchdogs, runs for minutes).
 */

#include "ai_chat_timer.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "joyinside_log.h"
#include "esp_timer.h"

#include "app_task.h"
#include "app_task_prio.h"

#include "drv_us673.h"

static const char *TAG = "ai_chat_timer";

/* 15s of inbound silence ends the turn. While the reply drains we re-poll
   shorter; MAX re-polls still "playing" with no tick = dead session, force-end. */
#define AI_CHAT_SILENCE_MS        (15 * 1000)
#define AI_CHAT_DRAIN_RECHECK_MS  (2 * 1000)
#define AI_CHAT_MAX_DRAIN_WAITS   (15)   /* ~30s cap on draining before force-end */

/* Worker task: low priority (below WS_CLIENT=5, see app_task_prio.h), unpinned. */
#define AI_CHAT_WORKER_PRIO       (3)
#define AI_CHAT_WORKER_STACK      (4 * 1024)

static esp_timer_handle_t s_timer;                 /* one-shot; module-private */
static TaskHandle_t       s_worker;                /* dedicated teardown task */
static ai_chat_timer_timeout_cb_t s_on_timeout;    /* injected session teardown */
static int s_drain_waits;                          /* worker-owned; reset by tick */

static void rearm(uint32_t delay_ms)
{
    if (s_timer == NULL) {
        return;
    }
    esp_timer_stop(s_timer);
    esp_err_t err = esp_timer_start_once(s_timer, (uint64_t)delay_ms * 1000);
    if (err != ESP_OK) {
        joyinside_log_warn(TAG, "timer rearm (%u ms) failed: %s", (unsigned)delay_ms, esp_err_to_name(err));
    }
}

static void end_session(void)
{
    s_drain_waits = 0;
    if (s_on_timeout != NULL) {
        s_on_timeout();
    }
}

/* esp_timer task: only wake the worker (lesson #15). */
static void silence_timer_cb(void *arg)
{
    (void)arg;
    if (s_worker != NULL) {
        xTaskNotifyGive(s_worker);
    }
}

static void chat_timer_worker(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        if (drv_us673_is_playing()) {
            if (drv_us673_is_book()) {
                /* Audiobook self-watchdogs and runs for minutes; exempt from the
                   drain cap so the ~30s force-end doesn't tear it down mid-book. */
                rearm(AI_CHAT_DRAIN_RECHECK_MS);
            } else if (++s_drain_waits > AI_CHAT_MAX_DRAIN_WAITS) {
                joyinside_log_warn(TAG, "reply not draining after %d rechecks; force-ending session",
                         AI_CHAT_MAX_DRAIN_WAITS);
                end_session();
            } else {
                rearm(AI_CHAT_DRAIN_RECHECK_MS);
            }
        } else {
            end_session();
        }
    }
}

esp_err_t ai_chat_timer_init(ai_chat_timer_timeout_cb_t on_timeout)
{
    if (on_timeout == NULL) {
        joyinside_log_err(TAG, "on_timeout is NULL");
        return ESP_ERR_INVALID_ARG;
    }
    if (s_worker != NULL) {
        joyinside_log_err(TAG, "already initialised");
        return ESP_ERR_INVALID_STATE;
    }

    s_on_timeout = on_timeout;
    s_drain_waits = 0;

    const esp_timer_create_args_t args = {
        .callback        = silence_timer_cb,
        .arg             = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name            = "ai_chat",
    };
    esp_err_t err = esp_timer_create(&args, &s_timer);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to create silence timer: %s", esp_err_to_name(err));
        s_on_timeout = NULL;
        return err;
    }

    const app_task_spec_t spec = {
        .name        = "ai_chat_to",
        .fn          = chat_timer_worker,
        .stack_bytes = AI_CHAT_WORKER_STACK,
        .priority    = AI_CHAT_WORKER_PRIO,
        .core_id     = APP_TASK_CORE_ANY,
        .caps        = 0,
    };
    err = app_task_create(&spec, NULL, &s_worker);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to create worker task: %s", esp_err_to_name(err));
        esp_timer_delete(s_timer);
        s_timer = NULL;
        s_on_timeout = NULL;
        return err;
    }

    joyinside_log_info(TAG, "Init 'ai_chat_timer': %d ms silence window", AI_CHAT_SILENCE_MS);
    return ESP_OK;
}

void ai_chat_timer_tick(void)
{
    s_drain_waits = 0;
    rearm(AI_CHAT_SILENCE_MS);
}

void ai_chat_timer_stop(void)
{
    if (s_timer != NULL) {
        esp_timer_stop(s_timer);
    }
    s_drain_waits = 0;
}
