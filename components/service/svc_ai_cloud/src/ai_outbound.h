/*
 * AI 对话出站控制帧（CLIENT_VOICE_CHAT_UPDATE / CLIENT_INTERRUPT）。
 * 通过 ai_ws_client 的串行发送路径发送，无需额外加锁。MID 由
 * ai_outbound_session_begin() 写入，打断与有声书保活等发送路径读取。
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 开始对话轮次，生成新 MID 并发送 CLIENT_VOICE_CHAT_UPDATE
 *
 * @note 发送音频配置和 deviceToken 初始化帧；服务端的
 *       SERVER_VOICE_CHAT_UPDATED 事件会打开会话就绪门。KV 中尚无
 *       deviceToken JWT 时退化为仅音频初始化。
 *
 * @return ESP_OK、ESP_ERR_NO_MEM、ESP_ERR_INVALID_STATE（未连接）或 ESP_FAIL
 */
esp_err_t ai_outbound_session_begin(void);

/**
 * @brief 为当前会话发送 CLIENT_INTERRUPT（插话/唤醒词去重）
 *
 * @note 使用最近一次 ai_outbound_session_begin() 生成的 MID。先发送
 *       CLIENT_AUDIO_FINISH，使云端丢弃该会话已缓冲的音频；FINISH
 *       采用尽力发送，失败不会阻止 INTERRUPT。
 *
 * @return ESP_OK、ESP_ERR_NO_MEM、ESP_ERR_INVALID_STATE（未连接）或 ESP_FAIL
 */
esp_err_t ai_outbound_send_interrupt(void);

/**
 * @brief 请求云端播报任意文本（CLIENT_INPUT_TEXT_TO_SPEECH）
 *
 * @note 使用当前会话 MID；调用方须先打断正在进行的回复。
 *
 * @param[in] text 供云端合成的 NUL 结尾 UTF-8 文本
 *
 * @return ESP_OK、ESP_ERR_INVALID_ARG（NULL）、ESP_ERR_INVALID_STATE（无 MID）、
 *         ESP_ERR_NO_MEM 或 ESP_FAIL
 */
esp_err_t ai_outbound_text_to_speech(const char *text);

/* ── 有声书（AUDIO_BOOK）上行事件 ─────────────────────────────────────────────
 * ai_book 使用当前会话 MID 和毫秒级纪元时间戳 "t" 发送。
 * 尚未生成 MID 时返回 ESP_ERR_INVALID_STATE。 */

/**
 * @brief 上报章节开始播放（AUDIO_BOOK_PLAY）
 *
 * @param[in] book_id bookId
 * @param[in] chapter_id chapterId
 *
 * @return 成功返回 ESP_OK，否则返回发送、格式或状态错误码
 */
esp_err_t ai_outbound_book_play(const char *book_id, const char *chapter_id);

/**
 * @brief 上报章节停止播放（AUDIO_BOOK_STOP）
 *
 * @param[in] book_id bookId
 * @param[in] chapter_id chapterId
 * @param[in] progress 已播放秒数
 * @param[in] finish 章节自然播放完毕时为 true，服务端可继续下一章
 *
 * @return 成功返回 ESP_OK，否则返回发送、格式或状态错误码
 */
esp_err_t ai_outbound_book_stop(const char *book_id, const char *chapter_id, int progress, bool finish);

/**
 * @brief 发送一次有声书保活事件（AUDIO_BOOK_PING）
 *
 * @return 成功返回 ESP_OK，否则返回发送、格式或状态错误码
 */
esp_err_t ai_outbound_book_ping(void);

#ifdef __cplusplus
}
#endif
