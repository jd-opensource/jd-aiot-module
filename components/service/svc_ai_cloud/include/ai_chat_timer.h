/* 对话静默超时定时器：到期后结束本轮对话。 */

#pragma once

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

    /**
     * @brief 会话静默超时后调用的回调，由工作任务调用。
     * @return 无返回值；回调负责结束上层会话。
     * @note 回调由工作任务而非 esp_timer 任务调用，因此允许执行阻塞写入。
     */
    typedef void (*ai_chat_timer_timeout_cb_t)(void);

    esp_err_t ai_chat_timer_init(ai_chat_timer_timeout_cb_t on_timeout);

    void ai_chat_timer_tick(void);

    esp_err_t ai_chat_timer_set_silence_seconds(uint16_t seconds);

    uint16_t ai_chat_timer_get_silence_seconds(void);

    void ai_chat_timer_stop(void);

#ifdef __cplusplus
}
#endif
