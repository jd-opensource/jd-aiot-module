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

/* 退出对话的发起方，决定是否通知云端、退出后有声书怎么处理。 */
typedef enum
{
    AI_DIALOGUE_EXIT_CLOUD,   /* 云端要求退出：云端已知，不再发 CLIENT_INTERRUPT */
    AI_DIALOGUE_EXIT_TIMEOUT, /* 本地静默超时：需要向云端发 CLIENT_INTERRUPT */
    AI_DIALOGUE_EXIT_HOST,    /* 主机 0x040A 要求停止：退出所有音频，不续播有声书 */
} ai_dialogue_exit_from_t;

void ai_dialogue_end_session(bool send_interrupt);

void ai_dialogue_exit(ai_dialogue_exit_from_t from);

void ai_dialogue_set_tts_forward(bool enable);

void ai_dialogue_init(void);

void ai_dialogue_forward_tts(const char *text, int len);

void ai_dialogue_forward_asr(const char *text, int len);

void ai_dialogue_on_at_frame(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx);

#ifdef __cplusplus
}
#endif
