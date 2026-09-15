/*
 * AI 对话、有声书和保活事件的出站接口。
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 开始对话轮次，生成新 MID 并发送会话初始化事件。
 *
 * @param 无。
 * @return 成功返回 ESP_OK；失败返回内存、连接、发送或格式错误码。
 */
esp_err_t ai_outbound_session_begin(void);

/**
 * @brief 为当前会话发送音频结束和打断事件。
 *
 * @param 无。
 * @return 返回打断事件的发送结果。
 */
esp_err_t ai_outbound_send_interrupt(void);

/**
 * @brief 请求云端播报指定文本。
 *
 * @param[in] text 待合成的 NUL 结尾 UTF-8 文本。
 * @return 成功返回 ESP_OK；失败返回参数、状态、内存、发送或格式错误码。
 */
esp_err_t ai_outbound_text_to_speech(const char *text);

/**
 * @brief 上报有声书章节开始播放。
 *
 * @param[in] book_id 书籍标识。
 * @param[in] chapter_id 章节标识。
 * @return 成功返回 ESP_OK；失败返回参数、状态、发送或格式错误码。
 */
esp_err_t ai_outbound_book_play(const char *book_id, const char *chapter_id);

/**
 * @brief 上报有声书章节停止播放及进度。
 *
 * @param[in] book_id 书籍标识。
 * @param[in] chapter_id 章节标识。
 * @param[in] progress 已播放秒数。
 * @param[in] finish 是否自然播放完毕。
 * @return 成功返回 ESP_OK；失败返回参数、状态、发送或格式错误码。
 */
esp_err_t ai_outbound_book_stop(const char *book_id, const char *chapter_id, int progress, bool finish);

/**
 * @brief 发送一次有声书会话保活事件。
 *
 * @param 无。
 * @return 成功返回 ESP_OK；失败返回状态、发送或格式错误码。
 */
esp_err_t ai_outbound_book_ping(void);

#ifdef __cplusplus
}
#endif
