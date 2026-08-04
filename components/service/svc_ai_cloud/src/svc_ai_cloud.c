#include "svc_ai_cloud.h"

#include <stdbool.h>

#include "joyinside_log.h"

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
#include "drv_us673.h"
#include "ai_book.h"

static const char *TAG = "svc_ai_cloud";

static volatile bool s_connecting;

static bool wifi_is_ready(void)
{
    return app_system_get_state() >= APP_SYS_WIFI_READY &&
           app_system_get_state() != APP_SYS_UNKNOWN;
}

static void connect_task(void *arg)
{
    (void)arg;

    if (ai_auth_ensure_botid() != ESP_OK) {
        joyinside_log_err(TAG, "botid provisioning failed; AI cloud connect aborted");
        app_event_post(APP_EVT_AI_CLOUD_ERROR);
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

    /* Debounce. s_connecting covers the pre-start window (spawn .. WS start,
       incl. the blocking ensure_botid); ai_ws_client_is_active() covers from a
       successful start until the link's next terminal event. Their union leaves
       no gap, so a repeated CLOUD_CONNECT (e.g. the reconnect scheduler) never
       spawns a duplicate connect or re-starts an in-flight client. This handler
       runs on the single event-pump task, so the flag needs no lock. */
    if (ai_ws_client_is_active() || s_connecting) {
        joyinside_log_warn(TAG, "AI cloud connect ignored: already connected/connecting");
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

/* US673 wake word. Runs on the event-pump task. Dialog orchestration lives here
   (svc_ai_cloud owns the session / send task / reconnect), 1:1 with the
   reference wake_up_process (temp_code/main/main.c). The player-channel resets
   run first (fixed order), then the prompt is chosen by connection/session
   state — so reset_owner always precedes the prompt enqueue. */
static void on_wakeup(const app_event_t *evt, void *ctx)
{
    (void)evt;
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
        drv_us673_play_prompt("wifi_connect_failed.mp3");
        drv_us673_set_chat_active(false);
        return;
    }

    drv_us673_set_chat_active(true);
    if (ai_dialogue_is_active()) {
        /* Already in a conversation: tell the agent the user barged in, chirp. */
        ai_outbound_send_interrupt();
        drv_us673_play_prompt("I_here2.mp3");
    } else {
        /* Fresh turn on a hot link: init the session, chirp. (A cold connect
           still in flight is caught up by on_ai_cloud_connected.) The active flag
           flip also sends WRITE_DIALOGUE_STATUS(START) to the module. */
        ai_outbound_session_begin();
        ai_dialogue_set_active(true);
        drv_us673_play_prompt("I_comeon.mp3");
    }
    ai_chat_timer_tick();
}

/* AI cloud link came up. Runs on the event-pump task. If a wake started a turn
   while the connect was still in flight (cold connect), send the init now. */
static void on_ai_cloud_connected(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;
    /* A fresh link must re-handshake: drop any stale ready gate so the uplink
       task cannot push opus between reconnect and the new SERVER_VOICE_CHAT_UPDATED. */
    ai_session_clear_ready();
    if (ai_dialogue_is_active()) {
        ai_outbound_session_begin();
    }
}

/* Session-timeout teardown. Runs on the chat-timer worker task (never the
   esp_timer task), and only after ai_chat_timer's worker has confirmed playback
   drained — so it is safe to do blocking WS/CIAS writes here. */
static void on_chat_timeout(void)
{
    /* End the turn through the shared funnel: stop uplink (ESP drop + source
       EXIT_WAKE_UP, lesson #6), tell the cloud (interrupt), clear the local
       player/session state, and send WRITE_DIALOGUE_STATUS(OVER). Runs on the
       chat-timer worker (safe for the interrupt WS send). */
    if (ai_book_has_resume_pending()) {
        /* A content-less round that interrupted a book (wake, then no cloud
           reply -> silence timeout): resume the book from the breakpoint
           instead of tearing it down. end_session aborts the in-flight download
           but keeps the resume context (ai_book_abort, not stop); the following
           resume re-arms the book task from the snapshot offset. No voice_exit:
           the book reclaiming the play channel is itself the "back to audiobook"
           signal, and the prompt would race the resumed stream over the ring. */
        ai_dialogue_end_session(true);
        ai_book_resume();
    } else {
        ai_dialogue_end_session(true);
        /* 1:1 with legacy chat_timeout: chirp the exit prompt after teardown. The
           prompt is async (enqueued to the US673 prompt queue); the prompt task
           interrupts any in-flight TTS and resets the ring itself, so it lands
           cleanly regardless of whether end_session's play_reset was a no-op
           (it is a no-op when the round generation no longer matches the owner). */
        drv_us673_play_prompt("voice_exit.mp3");
    }
    joyinside_log_info(TAG, "AI dialog session timed out; ended");
}

/* A cloud reply finished playing (US673 0x020d). Runs on the event-pump task
   (posted from the driver's on_reply_finished). Round-end processing. */
static void on_reply_finished(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    ai_book_on_reply_finished();

    /* Refresh the silence window: the reply just played out, so the turn is a
       genuine activity boundary — arm a fresh 15s window for the next turn.
       (Re-opening the mic without a wake word is deferred per approved
       decision #3.) */
    ai_chat_timer_tick();
}

/* Factory-reset teardown (DI seam, called synchronously from app_system's
   on_factory_reset). Hard-stops the cloud producers so they stop driving the
   US673 play channel before reset.mp3 takes it: cancel the audiobook download,
   inhibit auto-reconnect, and close the WebSocket. Without this the still-alive
   ai_book download keeps writing MP3 into the shared ring and collides with
   reset.mp3 over the play channel -> US673 0x020d storm during the restart
   window (same collision ai_dialogue_end_session's comment warns of).

   Deliberately NOT ai_dialogue_end_session(): that is the graceful end-of-turn
   funnel — it also sends EXIT_WAKE_UP to US673 and WRITE_DIALOGUE_STATUS(OVER)
   to the module, which are pointless courtesies right before esp_restart() and
   whose CIAS TX would race the reset.mp3 prompt's START handshake on the
   half-duplex US673 TX queue. The US673 play channel itself is left for the
   prompt task to take (it interrupts TTS + clears the ring + cuts PLAY_PROMPT
   in its own handshake), so no play_reset here either — that avoids a stale-
   round WARN when no cloud round owns the channel. Runs on the event-pump task;
   the brief blocking ws close (5 ms) is fine since the device is about to
   restart anyway. */
static void on_reset_teardown(void)
{
    ai_book_stop();               /* cancel download: book_task aborts on next chunk */
    ai_reconnect_suppress(true);  /* deliberate close: don't auto-reconnect */
    (void)ai_ws_client_disconnect();
    joyinside_log_info(TAG, "AI cloud torn down for factory reset");
}

static esp_err_t svc_ai_cloud_init(void *ctx)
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

    err = ai_reconnect_init();
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "ai_reconnect_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = app_event_subscribe(APP_EVT_WAKEUP, on_wakeup, ctx);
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

    /* Route the inbound dialogue/audio-linkage commands (0x0405/0406/0409/040a/
       040b/040E) here: they act on the dialog session state this service owns. */
    ai_dialogue_init();   /* restore persisted TTS/ASR subtitle-forward gate before frames can arrive */
    svc_at_uart_set_dialogue_handler(ai_dialogue_on_at_frame, NULL);

    /* Wire the factory-reset teardown DI seam: app_system calls this synchronously
       from its reset handler so the cloud/audiobook producers stop before the
       reset prompt takes the US673 play channel (prevents the 0x020d storm). */
    app_system_set_reset_teardown(on_reset_teardown);

    joyinside_log_info(TAG, "Init 'svc_ai_cloud': auth + WebSocket + session/uplink/timer/reconnect wired");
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
