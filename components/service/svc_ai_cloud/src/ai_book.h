/*
 * Audiobook playback controller: streams chapter MP3 over HTTPS into the US673
 * play channel; one book task + a ping timer/worker. Control state is guarded by
 * _b.lock; hot-path book-task reads are volatile/unlocked.
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Atomically copy chapter parameters and arm playback
 * @param[in]  id           bookId (required)
 * @param[in]  chapter_id   chapterId (required)
 * @param[in]  audio_url    chapter MP3 URL (required)
 * @param[in]  include_tts  whether a lead-in TTS precedes the chapter
 * @param[in]  duration_s   chapter duration in seconds; <=0 uses 160KB fallback
 * @return ESP_OK, ESP_ERR_INVALID_ARG (NULL string), or ESP_FAIL (lazy init)
 */
esp_err_t ai_book_start(const char *id, const char *chapter_id,
                        const char *audio_url, bool include_tts, int duration_s);

/** Cache parameters without arming playback. Prefer ai_book_start for cloud commands. */
esp_err_t ai_book_set_params(const char *id, const char *chapter_id,
                             const char *audio_url, bool include_tts, int duration_s);

/**
 * @brief  Start playing the cached chapter (AUDIO_BOOK_PLAY)
 *
 * @note   Registers a pending chapter and wakes the book task; late stop/wake
 *         cancels it before pickup. (Re)starts the keepalive.
 *
 * @return ESP_OK, or ESP_FAIL if lazy init failed
 */
esp_err_t ai_book_play(void);

/**
 * @brief  Stop playback on cloud request (AUDIO_BOOK_STOP)
 *
 * @note   Explicit stop: cancels pending + in-flight chapters and voids any
 *         wake-armed resume context (book will not come back).
 *
 * @return ESP_OK (no-op if never initialised)
 */
esp_err_t ai_book_stop(void);

/**
 * @brief  Abort an in-flight chapter but keep a wake-armed resume context
 *
 * @note   Like ai_book_stop but keeps the resume context for a later
 *         ai_book_resume(). Used by the session teardown funnel.
 *
 * @return ESP_OK (no-op if never initialised)
 */
esp_err_t ai_book_abort(void);

/**
 * @brief  Whether a wake-armed resume is pending
 *
 * @note   True until consumed by ai_book_resume() or voided by play/stop.
 *
 * @return true if a resume is pending
 */
bool ai_book_has_resume_pending(void);

/**
 * @brief  Wake-word barge-in while a book is playing
 *
 * @note   MUST run before drv_us673_play_reset() so the breakpoint
 *         (dl_pos - pending_bytes) is still valid. Aborts the download and
 *         snapshots the resume context; never touches the play channel.
 */
void ai_book_on_wake(void);

/**
 * @brief  Resume the wake-interrupted chapter after the dialog round ends
 *
 * @note   Replays from the breakpoint without lead-in TTS; no-op if no resume
 *         context or superseded by play/stop.
 *
 * @return ESP_OK (no-op if nothing to resume)
 */
esp_err_t ai_book_resume(void);

/**
 * @brief  Whether the audiobook body currently owns the shared play channel
 *
 * @return true while the chapter body is streaming
 */
bool ai_book_body_is_streaming(void);

/**
 * @brief  Notify audiobook worker that a cloud TTS binary frame arrived
 *
 * @note   From the WS binary handler; start gate for includeTTS rounds.
 */
void ai_book_on_tts_audio(void);

/**
 * @brief  Notify audiobook worker that US673 reported playback finished
 *
 * @note   Wakes the book task only; round-end work stays in svc_ai_cloud.
 */
void ai_book_on_reply_finished(void);

/**
 * @brief Notify the book worker that US673 lost its playback engine state
 */
void ai_book_on_us673_restart(void);

#ifdef __cplusplus
}
#endif
