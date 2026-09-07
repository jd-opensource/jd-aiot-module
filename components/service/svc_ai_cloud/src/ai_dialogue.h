/*
 * 对话/音频联动 AT 桥接层。管理轮次开启标记（s_in_chat）、
 * WRITE_DIALOGUE_STATUS 通知、TTS/ASR 字幕转发和入站命令处理。
 * 标记跨任务无锁访问，状态检查与切换不具备原子性。
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 设置“对话轮次开启”状态，并在状态变化时通知模组
 *
 * @note 状态相同时不重复入队；状态判断、写入和 AT 入队并非跨任务原子操作，
 *       调用方应避免并发切换。
 *
 * @param[in] active true 表示轮次开启，false 表示轮次结束
 */
void ai_dialogue_set_active(bool active);

/**
 * @brief 查询对话轮次当前是否开启
 */
bool ai_dialogue_is_active(void);

/**
 * @brief 结束当前对话轮次（共用会话收尾入口）
 *
 * @note 停止上行、关闭就绪门、清理播放器和会话状态，并发送 OVER 通知；
 *       可能等待有声书锁及同步 WebSocket 发送，不保证有限时长内返回。
 *
 * @param[in] send_interrupt 是否同时发送 CLIENT_INTERRUPT。在 WS DATA 任务
 *                           （VOICE_CHAT_EXIT）中传 false，避免重入发送。
 */
void ai_dialogue_end_session(bool send_interrupt);

/**
 * @brief 启用或禁用向模组转发字幕（TTS/ASR 文本）
 */
void ai_dialogue_set_tts_forward(bool enable);

/**
 * @brief 从 NVS 恢复持久化的 TTS 转发门（启动时调用一次）
 */
void ai_dialogue_init(void);

/**
 * @brief 向模组屏幕转发一句 TTS 字幕（TTS_SENTENCE 0x0408）
 *
 * @note 仅在启用转发时生效；长文本拆分为不超过 512 字节的帧。
 */
void ai_dialogue_forward_tts(const char *text, int len);

/**
 * @brief 向模组屏幕转发一段 ASR 文本（ASR_TEXT 0x040F）
 *
 * @note 仅在启用转发时生效；长文本拆分为不超过 512 字节的帧。
 */
void ai_dialogue_forward_asr(const char *text, int len);

/**
 * @brief 处理入站对话命令（通过 svc_at_uart 注册）
 *
 * @note 运行于 AT RX 任务，并自行发送每条 AT 响应。
 */
void ai_dialogue_on_at_frame(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx);

#ifdef __cplusplus
}
#endif
