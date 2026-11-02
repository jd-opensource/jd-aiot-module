/*
 * 对话与音频联动 AT 桥接接口：管理对话轮次状态、统一会话收尾、
 * 字幕转发门以及入站对话命令分派。
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 设置对话轮次是否开启，并仅在状态变化时通知模组。
 * @param[in] active true 表示开启轮次，false 表示结束轮次。
 * @return 无返回值。
 */
void ai_dialogue_set_active(bool active);

/**
 * @brief 查询当前对话轮次是否开启。
 * @return 轮次已开启时返回 true，否则返回 false。
 */
bool ai_dialogue_is_active(void);

/**
 * @brief 结束当前对话轮次并统一清理音频、会话和计时状态。
 * @param[in] send_interrupt true 表示同时向云端发送打断消息，false 表示不发送。
 * @return 无返回值。
 */
void ai_dialogue_end_session(bool send_interrupt);

/**
 * @brief 设置 TTS 与 ASR 字幕转发开关，并写入 Flash。
 * @param[in] enable true 表示允许转发字幕，false 表示禁止转发。
 * @return 无返回值。
 */
void ai_dialogue_set_tts_forward(bool enable);

/**
 * @brief 从 Flash 读取字幕转发开关。
 * @return 无返回值。
 */
void ai_dialogue_init(void);

/**
 * @brief 向模组屏幕转发一段 TTS 字幕，并按 AT 载荷上限分帧。
 * @param[in] text 待转发的 TTS 文本起始地址。
 * @param[in] len 待转发文本的字节数。
 * @return 无返回值；转发关闭、地址为空或长度无效时不发送。
 */
void ai_dialogue_forward_tts(const char *text, int len);

/**
 * @brief 向模组屏幕转发一段 ASR 文本，并按 AT 载荷上限分帧。
 * @param[in] text 待转发的 ASR 文本起始地址。
 * @param[in] len 待转发文本的字节数。
 * @return 无返回值；转发关闭、地址为空或长度无效时不发送。
 */
void ai_dialogue_forward_asr(const char *text, int len);

/**
 * @brief 在 AT RX 任务中按命令字处理入站对话控制帧并发送对应响应。
 * @param[in] action_id 入站 AT 命令字。
 * @param[in] payload 入站命令载荷起始地址，命令无载荷时可为 NULL。
 * @param[in] len 入站命令载荷的字节数。
 * @param[in] ctx 注册处理器时附带的上下文，本实现不使用。
 * @return 无返回值。
 */
void ai_dialogue_on_at_frame(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx);

#ifdef __cplusplus
}
#endif
