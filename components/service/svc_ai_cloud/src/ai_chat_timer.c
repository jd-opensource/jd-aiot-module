/*
 * ai_chat_timer.c — dialog silence/timeout watchdog. See ai_chat_timer.h.
 *
 * Mechanism only. The 15s silence window is a private esp_timer (self-locking).
 * tick() re-arms it from the WS task (non-blocking). On expiry the esp_timer
 * callback runs on the shared esp_timer task and does nothing but notify a
 * dedicated low-priority worker (lesson #15: a blocking WS/CIAS write here would
 * starve every other soft timer). The worker owns the reschedule state and runs
 * the injected teardown: if US673 is still draining a reply it reschedules and
 * waits (lesson #4: do not cut the tail audio), bounded so a stuck/dead session
 * self-terminates instead of being kept alive forever (an audiobook is exempt: it
 * plays for minutes and self-watchdogs, so the session must not force-end mid-book);
 * otherwise it ends the session via on_timeout.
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

/* 15s of inbound silence ends the turn. While the reply is still draining we
   re-poll on a shorter interval; MAX consecutive re-polls with US673 still
   "playing" (and no new tick to reset the count) means a dead session, which we
   then force-terminate instead of rescheduling forever. */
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
                /* An audiobook is playing, not a draining cloud reply. A book runs
                   for minutes and owns its own stall/abort watchdog, so it must NOT
                   count toward the drain force-end cap — otherwise the ~30s cap tears
                   the session down mid-book and end_session() stops playback. The
                   reference had no cap: chat_timeout rescheduled indefinitely while
                   any playback was active (temp_code main.c chat_timeout ->
                   cias_play_is_active() reset-and-return). Mirror that here for the
                   book case: reschedule without growing s_drain_waits. The session
                   still ends once the book finishes (is_playing false) or a wake /
                   cloud-stop / module-stop intervenes. */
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
