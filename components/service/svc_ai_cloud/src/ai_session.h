/*
 * AI 对话会话状态机。消费 WS DATA：TEXT 数据累积后按 contentType/eventType
 * 解析分派 JSON，BINARY 将 TTS MP3 送入播放器。帧缓冲仅由 WebSocket 任务访问，
 * 会话门状态还会被其他收尾任务无锁读写。
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "esp_websocket_client.h"

#ifdef __cplusplus
extern "C"
{
#endif

    /**
     * @brief 分配会话帧累积缓冲区
     *
     * @note 使用 PSRAM 中的 WS_FRAME_MAX 缓冲区；可重复调用，并重置就绪门。
     *
     * @return ESP_OK 或 ESP_ERR_NO_MEM
     */
    esp_err_t ai_session_init(void);

    /**
     * @brief 处理一个 WebSocket DATA 帧，作为会话状态机入口
     *
     * @note 仅由 WS client 任务调用；data_ptr 只在回调期间有效。
     *       当前仅累积以 TEXT 操作码交付的数据，续帧操作码 0x00 会被忽略。
     *
     * @param[in] data WEBSOCKET_EVENT_DATA 提供的 esp_websocket_event_data_t
     */
    void ai_session_on_ws_data(const esp_websocket_event_data_t *data);

    /**
     * @brief 查询对话会话是否可承载上行音频
     *
     * @note WS 任务置位；事件、计时器和 AT 收尾路径可清除，AI_SEND 任务无锁读取。
     *
     * @return 云端确认会话初始化后返回 true，否则返回 false
     */
    bool ai_session_is_chat_ready(void);

    /**
     * @brief 清除对话就绪门，用于链路断开或新连接握手
     *
     * @note 在下次 SERVER_VOICE_CHAT_UPDATED 前关闭上行门。
     */
    void ai_session_clear_ready(void);

    /**
     * @brief 设置或清除 WS 下行门，丢弃已结束轮次的尾随帧
     *
     * @note 任一会话结束时置位，下次 SERVER_VOICE_CHAT_UPDATED 时内部清除；
     *       由 WS 任务和收尾任务访问，不加锁。
     *
     * @param[in] exited true 表示关闭下行门，false 表示打开
     */
    void ai_session_set_chat_exited(bool exited);

    /**
     * @brief 设置打断静音门，丢弃被中断轮次迟到的云音频与字幕
     *
     * @note 用户唤醒打断时置位，下一轮开始（CALL_AGENT_START_EVENT）或
     *       新会话打开（SERVER_VOICE_CHAT_UPDATED）时内部清除；由 WS 任务
     *       和唤醒路径访问，不加锁。
     *
     * @param[in] muted true 表示丢弃被中断轮次迟到的云音频与字幕，false 表示允许送入播放器
     */
    void ai_session_set_interrupt_muted(bool muted);

#ifdef __cplusplus
}
#endif
