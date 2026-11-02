/*
 * 自动重连事件消费者接口：管理断线后的指数退避调度及主动关闭期间的重连抑制。
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 创建单次退避定时器并订阅云端链路状态事件。
 * @return 初始化成功时返回 ESP_OK；定时器创建或事件订阅失败时返回对应错误码。
 */
esp_err_t ai_reconnect_init(void);

/**
 * @brief 抑制或恢复自动重连，进入抑制状态时同时取消待执行退避。
 * @param[in] suppress true 表示抑制自动重连，false 表示恢复自动重连。
 * @return 无返回值。
 */
void ai_reconnect_suppress(bool suppress);

/**
 * @brief 查询退避定时器是否已经调度了重连。
 * @return 存在待执行重连时返回 true，否则返回 false。
 */
bool ai_reconnect_is_pending(void);

#ifdef __cplusplus
}
#endif
