/*
 * 有声书播放控制器：通过 HTTPS 将章节 MP3 流式送入 US673 播放通道，
 * 使用播放任务及保活定时器/任务；字符串和续播上下文由 _b.lock 保护，
 * 部分控制字段由播放、保活及回调任务无锁访问。
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 原子复制章节参数并启动播放
 * @param[in] id           必填的 bookId
 * @param[in] chapter_id   必填的 chapterId
 * @param[in] audio_url    必填的章节 MP3 URL
 * @param[in] include_tts  章节前是否包含前导 TTS
 * @param[in] duration_s   章节时长（秒）；小于等于 0 时使用 160KB 默认预缓冲量
 * @return 成功返回 ESP_OK；OTA 期间返回 ESP_ERR_INVALID_STATE；参数为空返回
 *         ESP_ERR_INVALID_ARG；复制参数失败返回 ESP_ERR_NO_MEM；延迟初始化失败返回 ESP_FAIL
 */
esp_err_t ai_book_start(const char *id, const char *chapter_id,
                        const char *audio_url, bool include_tts, int duration_s);

/**
 * @brief 仅缓存章节参数，不启动播放
 * @param[in] id           必填的 bookId
 * @param[in] chapter_id   必填的 chapterId
 * @param[in] audio_url    必填的章节 MP3 URL
 * @param[in] include_tts  章节前是否包含前导 TTS
 * @param[in] duration_s   章节时长（秒）；小于等于 0 时按未知时长处理
 * @return 成功返回 ESP_OK；参数为空返回 ESP_ERR_INVALID_ARG；延迟初始化失败返回 ESP_FAIL
 * @note 云端命令应优先调用 ai_book_start。
 */
esp_err_t ai_book_set_params(const char *id, const char *chapter_id,
                             const char *audio_url, bool include_tts, int duration_s);

/**
 * @brief 播放已缓存的章节（AUDIO_BOOK_PLAY）
 * @note 登记待播章节并唤醒播放任务；任务接收前到达的停播或唤醒会取消该请求，
 *       同时重新启动保活。
 * @return 成功返回 ESP_OK；OTA 期间返回 ESP_ERR_INVALID_STATE；延迟初始化失败返回 ESP_FAIL
 */
esp_err_t ai_book_play(void);

/**
 * @brief 响应云端命令停止播放（AUDIO_BOOK_STOP）
 * @note 显式停播会取消待播及播放中的章节，并清除唤醒时保存的续播上下文。
 * @return 返回 ESP_OK；尚未初始化时不执行操作
 */
esp_err_t ai_book_stop(void);

/**
 * @brief 中止播放中的章节并保留唤醒续播上下文
 * @note 用于会话收尾，后续可调用 ai_book_resume 恢复播放。
 * @return 返回 ESP_OK；尚未初始化时不执行操作
 */
esp_err_t ai_book_abort(void);

/**
 * @brief 查询是否存在唤醒时保存的待续播上下文
 * @note 调用 ai_book_resume 消费该上下文，或调用播放/停播接口清除该上下文。
 * @return 存在待续播上下文时返回 true，否则返回 false
 */
bool ai_book_has_resume_pending(void);

/**
 * @brief 处理有声书播放期间的唤醒词打断
 * @return 无返回值
 * @note 必须在 drv_us673_play_reset() 前调用，确保续播断点有效；
 *       中止下载并保存续播上下文，不触碰已被唤醒接管的播放通道。
 */
void ai_book_on_wake(void);

/**
 * @brief 对话结束后恢复被唤醒打断的章节
 * @note 从断点恢复且不播放前导 TTS；无续播上下文或已被播放/停播请求取代时不执行操作。
 * @return 成功返回 ESP_OK；OTA 期间返回 ESP_ERR_INVALID_STATE；无可恢复内容时不执行操作
 */
esp_err_t ai_book_resume(void);

/**
 * @brief 查询当前书流轮次是否仍持有共享播放器
 * @return 正文播放或 EOF 后排空期间仍持有播放器时返回 true，否则返回 false
 */
bool ai_book_body_is_streaming(void);

/**
 * @brief 通知有声书任务已收到云端 TTS 二进制帧
 * @return 无返回值
 * @note 由 WebSocket 二进制帧处理流程调用，用于放行 includeTTS 播放轮次。
 */
void ai_book_on_tts_audio(void);

/**
 * @brief 通知有声书任务 US673 已完成播放
 * @return 无返回值
 * @note 仅唤醒播放任务，播放轮次收尾仍由 svc_ai_cloud 执行。
 */
void ai_book_on_reply_finished(void);

/**
 * @brief 通知有声书任务 US673 已丢失播放器状态
 * @return 无返回值
 */
void ai_book_on_us673_restart(void);

#ifdef __cplusplus
}
#endif
