/*
 * ai_book.h — audiobook (AUDIO_BOOK) playback controller (svc_ai_cloud internal).
 *
 * Clean-room port of temp_code/main/joyinside_ai_cloud/joyinside_book.c. The
 * ESP32 streams chapter MP3 over HTTPS (esp_http_client) and feeds it chunk by
 * chunk into the single US673 play channel via the drv_us673 book-producer path
 * (drv_us673_play_feed_book) — the same downstream link cloud TTS uses. One
 * persistent book task, woken by a start semaphore, runs a play cycle; a private
 * esp_timer + a dedicated worker carry the <=2s AUDIO_BOOK_PING keepalive.
 *
 * CONCURRENCY: the control state (state/pending/stop_req/stop_by_wake/resume_*)
 * is touched by FOUR task contexts — the WS/session task (set_params/play/stop/
 * resume), the event-pump task (on_wake), the esp_timer worker (ping) and the
 * book task itself. Every state migration is done inside _b.lock; hot-path reads
 * in the book task are volatile/unlocked. Read the project knowledge base
 * lessons #1/2/3/9/10/11/12/18/19/20 before changing anything here — they encode
 * ownership / timing / watchdog behaviour that is invisible in the code.
 *
 * The session mid used by the outbound AUDIO_BOOK events is owned by ai_outbound
 * (the dialog session), so this module carries no message handle.
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Cache the parameters for the next chapter to play
 *
 * @note   Called on the WS task from the AUDIO_BOOK_PLAY down-link handler,
 *         immediately before ai_book_play(). Lazily creates the book task and
 *         its resources on first use. Strings are copied.
 *
 * @param[in]  id           bookId (required)
 * @param[in]  chapter_id   chapterId (required)
 * @param[in]  audio_url    chapter MP3 URL (required)
 * @param[in]  include_tts  whether a lead-in TTS precedes the chapter
 *
 * @return
 *       - ESP_OK               Parameters cached
 *       - ESP_ERR_INVALID_ARG  A required string is NULL
 *       - ESP_FAIL             Lazy init failed
 */
esp_err_t ai_book_set_params(const char *id, const char *chapter_id,
                             const char *audio_url, bool include_tts);

/**
 * @brief  Start playing the cached chapter (AUDIO_BOOK_PLAY)
 *
 * @note   Registers a pending chapter and wakes the book task; whether/what to
 *         play is decided when the task picks it up, so a stop/wake arriving
 *         before pickup atomically cancels it. Also (re)starts the keepalive.
 *
 * @return ESP_OK on success, ESP_FAIL if lazy init failed
 */
esp_err_t ai_book_play(void);

/**
 * @brief  Stop playback on cloud request (AUDIO_BOOK_STOP)
 *
 * @note   Cancels a not-yet-started chapter and aborts an in-flight one; the
 *         book task cleans up the channel and reports progress itself. This is
 *         the "explicit stop" entry point — cloud AUDIO_BOOK_STOP, a device-side
 *         stop (e.g. a hardware key) and factory-reset teardown all call it. It
 *         voids any wake-armed resume context: the book will NOT come back.
 *
 * @return ESP_OK (no-op if never initialised)
 */
esp_err_t ai_book_stop(void);

/**
 * @brief  Abort an in-flight chapter but keep a wake-armed resume context
 *
 * @note   Same halt as ai_book_stop but does NOT void the resume context. The
 *         session teardown funnel (ai_dialogue_end_session) uses this: it must
 *         reclaim the shared play ring yet still allow a pending resume to fire
 *         after the dialog round (timeout / VOICE_CHAT_EXIT). A subsequent
 *         ai_book_resume() picks up the breakpoint.
 *
 * @return ESP_OK (no-op if never initialised)
 */
esp_err_t ai_book_abort(void);

/**
 * @brief  Whether a wake-armed resume is pending
 *
 * @note   True if a prior wake snapshotted a resume context that has not been
 *         consumed by ai_book_resume() or voided by a new play / explicit stop.
 *         The timeout / chat-exit paths use this to decide between resuming the
 *         book and the ordinary voice_exit teardown.
 *
 * @return true if a resume is pending
 */
bool ai_book_has_resume_pending(void);

/**
 * @brief  Wake-word barge-in while a book is playing
 *
 * @note   MUST be called before the player ring is reset (drv_us673_play_reset)
 *         so the resume breakpoint (dl_pos - pending_bytes) reads a valid
 *         backlog (lesson #19). Aborts the download and snapshots the resume
 *         context, but never touches the play channel — the wake handler takes
 *         it over for the new dialog session.
 */
void ai_book_on_wake(void);

/**
 * @brief  Resume the wake-interrupted chapter after the dialog round ends
 *
 * @note   Called when a dialog round ends (COMPLETE / timeout / VOICE_CHAT_EXIT)
 *         if a prior wake snapshotted a resume context (and it was not superseded
 *         by a new play / explicit stop). Replays from the breakpoint offset
 *         without the lead-in TTS. No-op otherwise.
 *
 * @return ESP_OK (no-op if nothing to resume)
 */
esp_err_t ai_book_resume(void);

/**
 * @brief  Notify audiobook worker that a cloud TTS binary frame arrived
 *
 * @note   Called from ai_session's WS binary handler after the frame passes the
 *         down-link gate. Used only as a start gate for includeTTS book rounds;
 *         actual TTS playback is still fed by ai_session.
 */
void ai_book_on_tts_audio(void);

/**
 * @brief  Notify audiobook worker that US673 reported playback finished
 *
 * @note   Called from svc_ai_cloud's APP_EVT_AI_REPLY_FINISHED handler. It only
 *         wakes the book task; round-end session work remains in svc_ai_cloud.
 */
void ai_book_on_reply_finished(void);

#ifdef __cplusplus
}
#endif
