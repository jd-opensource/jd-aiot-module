/*
 * 对话静默超时看门狗。tick() 由 WS 或上行任务重置 15 秒窗口；
 * 到期后工作任务等待回复排空（次数有上限），或调用 on_timeout 结束会话。
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 会话超时收尾回调
 *
 * @note 由工作任务而非 esp_timer 调用，可执行阻塞写入。
 */
typedef void (*ai_chat_timer_timeout_cb_t)(void);

/**
 * @brief 创建私有静默定时器及专用工作任务
 *
 * @param[in] on_timeout 工作任务执行的收尾回调，不得为 NULL
 *
 * @return ESP_OK、ESP_ERR_INVALID_ARG（NULL）、ESP_ERR_INVALID_STATE（已初始化）、
 *         ESP_ERR_NO_MEM 或底层创建错误
 */
esp_err_t ai_chat_timer_init(ai_chat_timer_timeout_cb_t on_timeout);

/**
 * @brief 启动或重置 15 秒静默窗口
 *
 * @note 非阻塞，仅应在真实对话活动时调用。
 */
void ai_chat_timer_tick(void);

/**
 * @brief 停止静默窗口
 *
 * @note 停止尚未触发的定时器并清零排空计数；已投递给工作任务的通知不会被撤回，
 *       工作任务仍可能立即结束会话，或执行排空检查并重新定时。未启动时调用也安全。
 */
void ai_chat_timer_stop(void);

#ifdef __cplusplus
}
#endif
