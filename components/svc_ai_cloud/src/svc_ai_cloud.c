#include "svc_ai_cloud.h"

#include <stdbool.h>

#include "esp_log.h"

#include "app_event.h"
#include "app_task.h"
#include "app_task_prio.h"
#include "app_system.h"
#include "ai_auth.h"
#include "ai_ws_client.h"
#include "ai_session.h"
#include "ai_outbound.h"
#include "ai_uplink.h"
#include "ai_chat_timer.h"
#include "ai_reconnect.h"
#include "drv_us673.h"
#include "ai_book.h"

static const char *TAG = "svc_ai_cloud";

static volatile bool s_connecting;

/* Whether a dialog turn is open on this device. Read/written only on the
   event-pump task (on_wakeup / on_ai_cloud_connected / on_chat_timeout), so it
   needs no lock. Distinct from the WS link state and from the session's
   chat_ready gate: it is the local "user is in a conversation" flag that decides
   barge-in vs cold session-begin on the next wake. */
static bool s_in_chat;

static bool wifi_is_ready(void)
{
    return app_system_get_state() >= APP_SYS_WIFI_READY &&
           app_system_get_state() != APP_SYS_UNKNOWN;
}

static void connect_task(void *arg)
{
    (void)arg;

    if (ai_auth_ensure_botid() != ESP_OK) {
        ESP_LOGE(TAG, "botid provisioning failed; AI cloud connect aborted");
        app_event_post(APP_EVT_AI_CLOUD_ERROR);
        goto done;
    }

    if (ai_ws_client_connect() != ESP_OK) {
        ESP_LOGE(TAG, "AI cloud WebSocket connect failed");
        app_event_post(APP_EVT_AI_CLOUD_ERROR);
        goto done;
    }
    /* CONNECTED / DISCONNECTED / ERROR now flow from the WS event handler. */

done:
    s_connecting = false;
    vTaskDelete(NULL);
}

static void on_cloud_connect(int event_id, void *ctx)
{
    (void)event_id;
    (void)ctx;

    /* Debounce. s_connecting covers the pre-start window (spawn .. WS start,
       incl. the blocking ensure_botid); ai_ws_client_is_active() covers from a
       successful start until the link's next terminal event. Their union leaves
       no gap, so a repeated CLOUD_CONNECT (e.g. the reconnect scheduler) never
       spawns a duplicate connect or re-starts an in-flight client. This handler
       runs on the single event-pump task, so the flag needs no lock. */
    if (ai_ws_client_is_active() || s_connecting) {
        ESP_LOGW(TAG, "AI cloud connect ignored: already connected/connecting");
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
        ESP_LOGE(TAG, "Failed to spawn AI cloud connect task");
        s_connecting = false;
    }
}

/* US673 wake word. Runs on the event-pump task. Dialog orchestration lives here
   (svc_ai_cloud owns the session / send task / reconnect), 1:1 with the
   reference wake_up_process (temp_code/main/main.c). The player-channel resets
   run first (fixed order), then the prompt is chosen by connection/session
   state — so reset_owner always precedes the prompt enqueue. */
static void on_wakeup(int event_id, void *ctx)
{
    (void)event_id;
    (void)ctx;

    /* Book barge-in FIRST, before any player reset: ai_book_on_wake snapshots the
       resume breakpoint as dl_pos - pending_bytes, and play_reset below clears the
       ring (pending -> 0). Reading it after the reset would lose the backlog and
       resume from the wrong offset (lesson #19). No-op if no book is playing. */
    ai_book_on_wake();

    /* 1:1 with wake_up_process: clear uplink, clear the player ring/ownership,
       release the half-duplex uplink block. reset_owner bumps the ownership
       generation so any in-flight cloud play_reset that crosses this becomes a
       no-op (lesson #1). */
    drv_us673_encode_reset();
    drv_us673_play_reset();
    drv_us673_reset_owner();
    drv_us673_uplink_block_clear();

    if (!wifi_is_ready() || !ai_ws_client_is_connected()) {
        /* Not ready: prompt the failure and make sure recording is off. */
        drv_us673_play_prompt("file://v/d/wifi_connect_failed.mp3");
        drv_us673_set_chat_active(false);
        return;
    }

    drv_us673_set_chat_active(true);
    if (s_in_chat) {
        /* Already in a conversation: tell the agent the user barged in, chirp. */
        ai_outbound_send_interrupt();
        drv_us673_play_prompt("file://v/d/I_here2.mp3");
    } else {
        /* Fresh turn on a hot link: init the session, chirp. (A cold connect
           still in flight is caught up by on_ai_cloud_connected.) */
        ai_outbound_session_begin();
        s_in_chat = true;
        drv_us673_play_prompt("file://v/d/I_comeon.mp3");
    }
    ai_chat_timer_tick();
}

/* AI cloud link came up. Runs on the event-pump task. If a wake started a turn
   while the connect was still in flight (cold connect), send the init now. */
static void on_ai_cloud_connected(int event_id, void *ctx)
{
    (void)event_id;
    (void)ctx;
    /* A fresh link must re-handshake: drop any stale ready gate so the uplink
       task cannot push opus between reconnect and the new SERVER_VOICE_CHAT_UPDATED. */
    ai_session_clear_ready();
    if (s_in_chat) {
        ai_outbound_session_begin();
    }
}

/* Session-timeout teardown. Runs on the chat-timer worker task (never the
   esp_timer task), and only after ai_chat_timer's worker has confirmed playback
   drained — so it is safe to do blocking WS/CIAS writes here. */
static void on_chat_timeout(void)
{
    /* End the turn: stop honouring uplink (ESP drop + source EXIT_WAKE_UP,
       lesson #6), tell the cloud, and clear the local player/session state. */
    drv_us673_set_chat_active(false);
    drv_us673_mic_stop();
    ai_session_clear_ready();
    ai_outbound_send_interrupt();
    s_in_chat = false;
    drv_us673_encode_reset();
    drv_us673_play_reset();
    ESP_LOGI(TAG, "AI dialog session timed out; ended");
}

/* A cloud reply finished playing (US673 0x020d). Runs on the event-pump task
   (posted from the driver's on_reply_finished). Round-end processing. */
static void on_reply_finished(int event_id, void *ctx)
{
    (void)event_id;
    (void)ctx;

    /* Refresh the silence window: the reply just played out, so the turn is a
       genuine activity boundary — arm a fresh 15s window for the next turn.
       (Re-opening the mic without a wake word is deferred per approved
       decision #3.) */
    ai_chat_timer_tick();
}

static esp_err_t svc_ai_cloud_init(void *ctx)
{
    esp_err_t err = app_event_subscribe(APP_EVT_CLOUD_CONNECT, on_cloud_connect, ctx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to subscribe APP_EVT_CLOUD_CONNECT: %s", esp_err_to_name(err));
        return err;
    }

    err = ai_session_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ai_session_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = ai_uplink_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ai_uplink_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = ai_chat_timer_init(on_chat_timeout);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ai_chat_timer_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = ai_reconnect_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ai_reconnect_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = app_event_subscribe(APP_EVT_WAKEUP, on_wakeup, ctx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to subscribe APP_EVT_WAKEUP: %s", esp_err_to_name(err));
        return err;
    }

    err = app_event_subscribe(APP_EVT_AI_CLOUD_CONNECTED, on_ai_cloud_connected, ctx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to subscribe APP_EVT_AI_CLOUD_CONNECTED: %s", esp_err_to_name(err));
        return err;
    }

    err = app_event_subscribe(APP_EVT_AI_REPLY_FINISHED, on_reply_finished, ctx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to subscribe APP_EVT_AI_REPLY_FINISHED: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "Init 'svc_ai_cloud': auth + WebSocket + session/uplink/timer/reconnect wired");
    return ESP_OK;
}

static const app_service_t s_service = {
    .name = "svc_ai_cloud",
    .init = svc_ai_cloud_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

const app_service_t *svc_ai_cloud_service(void)
{
    return &s_service;
}
