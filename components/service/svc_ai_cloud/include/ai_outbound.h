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
 * @brief 开始新对话轮次，生成新的会话 MID。
 *
 * @note 唤醒和独立播报各开一轮时调用，不发送任何报文。
 *
 * @param 无。
 * @return 无返回值。
 */
void ai_outbound_mid_rotate(void);

/**
 * @brief 查询最近一次配置更新是否缺少 MCP 凭据。
 *
 * @note 缺凭据时云端不提供设备控制能力；调用方可据此在凭据补齐后补发一次。
 *
 * @param 无。
 * @return true 表示缺少凭据，false 表示已带凭据。
 */
bool ai_outbound_config_missing_mcp(void);

/**
 * @brief 发送语音对话配置更新事件（CLIENT_VOICE_CHAT_UPDATE）。
 *
 * @note 每条 WS 连接只发一次（建连成功或重连后），使用当前 MID；调用前
 *       须先由 ai_outbound_mid_rotate() 生成 MID。正常对话轮次不重发。
 *
 * @param 无。
 * @return 成功返回 ESP_OK；失败返回内存、发送或格式错误码。
 */
esp_err_t ai_outbound_config_send(void);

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
