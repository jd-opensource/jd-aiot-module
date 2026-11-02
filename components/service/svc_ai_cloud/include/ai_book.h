/*
 * 有声书播放控制接口。
 * 函数说明写在 ai_book.c 的定义处；本文件只放声明，不重复注释。
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

esp_err_t ai_book_start(const char *id, const char *chapter_id,
                        const char *audio_url, bool include_tts, int duration_s);

esp_err_t ai_book_stop(void);

esp_err_t ai_book_abort(void);

bool ai_book_has_resume_pending(void);

void ai_book_on_wake(void);

esp_err_t ai_book_resume(void);

bool ai_book_body_is_streaming(void);

void ai_book_on_tts_audio(void);

void ai_book_on_reply_finished(void);

void ai_book_on_us673_restart(void);

#ifdef __cplusplus
}
#endif
