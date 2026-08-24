#include "ai_cloud.h"

#include <stdbool.h>

#include "joyinside_log.h"
#include "joyinside_time.h"

#include "app_event.h"
#include "app_task.h"
#include "app_task_prio.h"
#include "app_system.h"
#include "at_uart_service.h"
#include "ai_auth.h"
#include "ai_ws_client.h"
#include "ai_session.h"
#include "ai_outbound.h"
#include "ai_uplink.h"
#include "ai_chat_timer.h"
#include "ai_reconnect.h"
#include "ai_dialogue.h"
#include "ai_offline_keyword.h"
#include "drv_us673.h"
#include "ai_book.h"

static const char *TAG = "ai_cloud";

static volatile bool s_connecting;
static bool s_offline_keyword_ready;
static bool s_offline_failure_announced;

static void connect_task(void *arg)
{
    (void)arg;

    if (ai_auth_ensure_botid() != ESP_OK) {
        joyinside_log_err(TAG, "botid provisioning failed; AI cloud connect aborted");
        app_event_post(APP_EVT_AI_CLOUD_ERROR);
        goto done;
    }

    if (drv_us673_is_ota_running()) {
        goto done;
    }
    if (ai_ws_client_connect() != ESP_OK) {
        joyinside_log_err(TAG, "AI cloud WebSocket connect failed");
        app_event_post(APP_EVT_AI_CLOUD_ERROR);
        goto done;
    }
    /* CONNECTED / DISCONNECTED / ERROR now flow from the WS event handler. */

done:
    s_connecting = false;
    vTaskDelete(NULL);
}

static void on_cloud_connect(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    if (drv_us673_is_ota_running()) {
        return;
    }
    /* Debounce: s_connecting + ai_ws_client_is_active() cover the whole window,
       so a repeated CLOUD_CONNECT never spawns a duplicate connect. Runs on the
       event-pump task — flag needs no lock. */
    if (ai_ws_client_is_active() || s_connecting) {
        joyinside_log_warn(TAG, "AI cloud connect ignored: already connected/connecting");
        return;
    }
    if (!joyinside_time_is_valid()) {
        joyinside_log_warn(TAG, "System time invalid, waiting for time sync");
        return;
    }
    s_connecting = true;

    const app_task_spec_t spec = {
        .name        = "ai_ws_conn",
        .fn          = connect_task,
        .stack_bytes = APP_TASK_STACK_WS_CONNECT,
        .priority    = APP_TASK_PRIO_WS_CLIENT,
        .core_id     = APP_TASK_CORE_ANY,
        .caps        = 0,
    };
    if (app_task_create(&spec, NULL, NULL) != ESP_OK) {
        joyinside_log_err(TAG, "Failed to spawn AI cloud connect task");
        s_connecting = false;
    }
}

/* Nearest-wake arbitration won (or bypassed), on the event-pump task.
   Player-channel resets run first (fixed order), then the prompt is chosen
   by connection/session state. svc_near_wake gates the raw US673 wake. */
static void on_near_wake_win(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    if (drv_us673_is_ota_running()) {
        drv_us673_wake_acknowledge();
        return;
    }

    /* Book barge-in before any player reset: the resume breakpoint must be
       snapshotted while the ring backlog is still intact. */
    ai_book_on_wake();

    /* Clear uplink, player ring/ownership, and the half-duplex uplink block.
       reset_owner's generation bump makes in-flight cloud play_reset a no-op. */
    drv_us673_encode_reset();
    drv_us673_play_reset();
    drv_us673_reset_owner();
    drv_us673_uplink_block_clear();

    bool offline = !ai_ws_client_is_connected();
    if (s_offline_keyword_ready) {
        ai_offline_keyword_on_wake(offline);
        if (offline) {
            drv_us673_set_chat_active(false);
            ai_session_clear_ready();
            ai_dialogue_set_active(false);
            ai_chat_timer_stop();
            if (!s_offline_failure_announced) {
                s_offline_failure_announced = true;
                drv_us673_play_prompt("wifi_connect_failed.mp3");
            } else {
                drv_us673_play_prompt("I_comeon.mp3");
            }
            return;
        }
    }
    if (offline) {
        /* 离线模块不可用时，网络失败也只提示一次。 */
        if (!s_offline_failure_announced) {
            s_offline_failure_announced = true;
            drv_us673_play_prompt("wifi_connect_failed.mp3");
        }
        drv_us673_set_chat_active(false);
        return;
    }

    drv_us673_set_chat_active(true);
    if (ai_dialogue_is_active()) {
        /* Already in a conversation: tell the agent the user barged in, chirp. */
        ai_outbound_send_interrupt();
        drv_us673_play_prompt("I_here2.mp3");
    } else {
        /* Fresh turn on a hot link: init the session, chirp. (A cold connect in
           flight is caught up by on_ai_cloud_connected.) */
        ai_outbound_session_begin();
        ai_dialogue_set_active(true);
        drv_us673_play_prompt("I_comeon.mp3");
    }
    ai_chat_timer_tick();
}

/* Link up (event-pump task): re-handshake and send init if a wake started a turn mid-connect. */
static void on_ai_cloud_connected(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;
    if (drv_us673_is_ota_running()) {
        (void)ai_ws_client_disconnect();
        return;
    }
    /* 云端恢复后，下一次离线允许重新提示网络失败。 */
    s_offline_failure_announced = false;
    ai_session_clear_ready();
    if (ai_dialogue_is_active()) {
        ai_outbound_session_begin();
    }
}

/* 会话静默超时收尾。运行于 chat-timer worker(播放已排空),可安全阻塞写 WS/CIAS。 */
static void on_chat_timeout(void)
{
    if (drv_us673_is_ota_running()) {
        return;
    }
    /* 走统一收尾漏斗:停上行、通知云端、清本地状态、发 WRITE_DIALOGUE_STATUS(OVER)。 */
    if (ai_book_has_resume_pending()) {
        /* 无内容轮打断了有声书:从断点续播,不走 voice_exit 收尾(end_session 保留续播上下文)。 */
        ai_dialogue_end_session(true);
        ai_book_resume();
    } else {
        ai_dialogue_end_session(true);
        /* 收尾后异步播退出提示音;即使 end_session 的 play_reset 是 no-op 也能播。 */
        drv_us673_play_prompt("voice_exit.mp3");
    }
    joyinside_log_info(TAG, "AI dialog session timed out; ended");
}

/* Cloud reply finished playing (0x020d), on the event-pump task. Round-end processing. */
static void on_reply_finished(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    if (drv_us673_is_ota_running()) {
        return;
    }
    ai_book_on_reply_finished();

    /* Reply played out = activity boundary: arm a fresh 15s silence window. */
    ai_chat_timer_tick();
}

static void on_us673_restarted(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;
    if (drv_us673_is_ota_running()) {
        return;
    }
    ai_book_on_us673_restart();
}

/* OTA 开始后统一关闭语音链路。 */
static void on_ota_start(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;
    if (drv_us673_ota_begin() != ESP_OK) {
        joyinside_log_err(TAG, "OTA voice quiesce failed");
    }
    ai_offline_keyword_on_wake(false);
    ai_reconnect_suppress(true);
    ai_dialogue_end_session(false);
    ai_book_stop();
    (void)ai_ws_client_disconnect();
}

static void on_mcu_ota_end(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;
    drv_us673_ota_resume();
    ai_reconnect_suppress(false);
    app_event_post(APP_EVT_CLOUD_CONNECT);
}

static bool on_prompt_takeover(void *ctx)
{
    (void)ctx;
    ai_book_on_wake();
    /* 旧书流收尾交给提示音的 0x0217:新 US673 固件打断时真正关闭解码器。 */
    drv_us673_reset_owner();
    return ai_book_has_resume_pending();
}

static void on_prompt_done(bool took_book,
                           drv_us673_prompt_done_reason_t reason,
                           void *ctx)
{
    (void)ctx;
    if (!took_book || drv_us673_is_ota_running()) {
        return;
    }
    if (reason != DRV_US673_PROMPT_DONE_PLAYED) {
        joyinside_log_warn(TAG, "Book-preempting prompt ended with reason=%d; resuming from saved breakpoint",
                           (int)reason);
    }
    ai_book_resume();
}

/* Factory-reset teardown (called synchronously by app_system): stop the book
   download, suppress reconnect, close the WS so cloud producers don't collide
   with reset.mp3 over the play channel. Deliberately not end_session() — the
   EXIT_WAKE_UP/OVER courtesies are pointless right before esp_restart(). */
static void on_reset_teardown(void)
{
    drv_us673_set_prompt_callbacks(NULL, NULL, NULL);
    ai_book_stop();               /* cancel download and void any resume context */
    drv_us673_reset_owner();      /* retire the old book owner before reset.mp3 is queued */
    ai_reconnect_suppress(true);  /* deliberate close: don't auto-reconnect */
    (void)ai_ws_client_disconnect();
    joyinside_log_info(TAG, "AI cloud torn down for factory reset");
}

static esp_err_t ai_cloud_init(void *ctx)
{
    esp_err_t err = app_event_subscribe(APP_EVT_CLOUD_CONNECT, on_cloud_connect, ctx);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_CLOUD_CONNECT: %s", esp_err_to_name(err));
        return err;
    }

    err = ai_session_init();
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "ai_session_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = ai_uplink_init();
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "ai_uplink_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = ai_chat_timer_init(on_chat_timeout);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "ai_chat_timer_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = ai_offline_keyword_init();
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "ai_offline_keyword_init failed, using legacy offline wake: %s",
                          esp_err_to_name(err));
    } else {
        s_offline_keyword_ready = true;
    }

    err = ai_reconnect_init();
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "ai_reconnect_init failed: %s", esp_err_to_name(err));
        return err;
    }

#ifdef CONFIG_NEAR_WAKE_ENABLE_DEFAULT
    err = app_event_subscribe(APP_EVT_NEAR_WAKE_WIN, on_near_wake_win, ctx);
#else
    /* Near-wake not compiled in: respond directly to the US673 wake (legacy path). */
    err = app_event_subscribe(APP_EVT_WAKEUP, on_near_wake_win, ctx);
#endif
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_WAKEUP: %s", esp_err_to_name(err));
        return err;
    }

    err = app_event_subscribe(APP_EVT_AI_CLOUD_CONNECTED, on_ai_cloud_connected, ctx);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_AI_CLOUD_CONNECTED: %s", esp_err_to_name(err));
        return err;
    }

    err = app_event_subscribe(APP_EVT_AI_REPLY_FINISHED, on_reply_finished, ctx);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_AI_REPLY_FINISHED: %s", esp_err_to_name(err));
        return err;
    }

    err = app_event_subscribe(APP_EVT_US673_RESTARTED, on_us673_restarted, ctx);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_US673_RESTARTED: %s", esp_err_to_name(err));
        return err;
    }

    err = app_event_subscribe(APP_EVT_OTA_START, on_ota_start, ctx);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_OTA_START: %s", esp_err_to_name(err));
        return err;
    }
    err = app_event_subscribe(APP_EVT_MCU_OTA_END, on_mcu_ota_end, ctx);
    if (err != ESP_OK) {
        return err;
    }

    /* Route inbound dialogue commands to the handler this service owns. */
    ai_dialogue_init();   /* restore persisted TTS/ASR subtitle-forward gate before frames can arrive */
    svc_at_uart_set_dialogue_handler(ai_dialogue_on_at_frame, NULL);

    drv_us673_set_prompt_callbacks(on_prompt_takeover, on_prompt_done, NULL);

    /* Wire the factory-reset teardown DI seam so producers stop before the
       reset prompt takes the play channel. */
    app_system_set_reset_teardown(on_reset_teardown);

    joyinside_log_info(TAG, "Init 'ai_cloud': auth + WebSocket + session/uplink/timer/reconnect wired");
    return ESP_OK;
}

static const app_service_t s_service = {
    .name = "ai_cloud",
    .init = ai_cloud_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

const app_service_t *ai_cloud_service(void)
{
    return &s_service;
}
