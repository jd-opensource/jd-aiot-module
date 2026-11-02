/*
 * 对话静默超时看门狗。tick() 由 WS 或上行任务按 Flash 中保存的时长重置窗口；
 * 到期后工作任务在 US673 仍在播放回复时继续等待，回复播放停止后调用 on_timeout 结束会话。
 */

#pragma once

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

    /**
     * @brief 定义由工作任务调用的会话超时收尾回调。
     * @return 无返回值；回调负责完成上层会话收尾。
     * @note 回调由工作任务而非 esp_timer 任务调用，因此允许执行阻塞写入。
     */
    typedef void (*ai_chat_timer_timeout_cb_t)(void);

    /**
     * @brief 创建模块私有静默定时器和负责会话收尾的工作任务。
     * @param[in] on_timeout 会话超时时由工作任务执行的收尾回调，不得为 NULL。
     * @return 创建成功返回 ESP_OK；回调为空返回 ESP_ERR_INVALID_ARG；已经初始化返回
     *         ESP_ERR_INVALID_STATE；资源创建失败返回 ESP_ERR_NO_MEM 或对应底层错误码。
     */
    esp_err_t ai_chat_timer_init(ai_chat_timer_timeout_cb_t on_timeout);

    /**
     * @brief 启动或重置 Flash 中保存时长的对话静默窗口。
     * @return 无返回值；该接口非阻塞，仅应在真实对话活动发生时调用。
     */
    void ai_chat_timer_tick(void);

    /**
     * @brief 设置对话连续静默秒数并写入 Flash。
     * @param[in] seconds 静默秒数，范围1～3600。
     * @return ESP_OK表示成功；其他值表示参数错误或写入 Flash 失败。
     */
    esp_err_t ai_chat_timer_set_silence_seconds(uint16_t seconds);

    /**
     * @brief 查询当前对话连续静默秒数。
     * @return 当前静默秒数。
     */
    uint16_t ai_chat_timer_get_silence_seconds(void);

    /**
     * @brief 停止尚未触发的静默定时器。
     * @return 无返回值；未启动时调用也安全。
     * @note 已投递给工作任务的通知不会被撤回，工作任务仍可能立即结束会话，
     *       或在回复仍在播放时推迟收尾并重新定时。
     */
    void ai_chat_timer_stop(void);

#ifdef __cplusplus
}
#endif
