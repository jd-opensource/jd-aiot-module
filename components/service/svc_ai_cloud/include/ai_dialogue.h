/* 对话与音频联动：对话轮次、结束会话、字幕转发和入站命令分派。 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

void ai_dialogue_set_active(bool active);

bool ai_dialogue_is_active(void);

void ai_dialogue_end_session(bool send_interrupt);

void ai_dialogue_set_tts_forward(bool enable);

void ai_dialogue_init(void);

void ai_dialogue_forward_tts(const char *text, int len);

void ai_dialogue_forward_asr(const char *text, int len);

void ai_dialogue_on_at_frame(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx);

#ifdef __cplusplus
}
#endif
