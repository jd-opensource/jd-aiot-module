/* AI 对话会话状态机：解析 WS 文本 JSON，把 TTS 音频送播放器。 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "esp_websocket_client.h"

#ifdef __cplusplus
extern "C"
{
#endif

    esp_err_t ai_session_init(void);

    void ai_session_on_ws_data(const esp_websocket_event_data_t *data);

    bool ai_session_is_chat_ready(void);

    void ai_session_clear_ready(void);

    /* 清空 WS 文本帧累积缓冲与错位计数，连接建立/断开时调用。 */
    void ai_session_reset_frame_buffer(void);

    void ai_session_begin_round(void);

    void ai_session_set_chat_exited(bool exited);

    void ai_session_set_interrupt_muted(bool muted);

#ifdef __cplusplus
}
#endif
