/*
 * 自动重连事件消费者。非主动 DISCONNECTED/ERROR 按 2 秒至 60 秒指数退避发布
 * APP_EVT_CLOUD_CONNECT；既有连接路径通过 ai_ws_client_is_active()||s_connecting 去重。
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 将自动重连消费者接入事件总线
 *
 * @note 订阅链路状态主题并创建单次退避定时器。处理器不阻塞，定时器回调仅发布连接事件。
 *
 * @return ESP_OK、ESP_ERR_NO_MEM（定时器）或订阅失败码
 */
esp_err_t ai_reconnect_init(void);

/**
 * @brief 抑制或恢复自动重连
 *
 * @note true 会取消待执行退避，之后由所有者自行重连。
 *
 * @param[in] suppress true 表示抑制重连，false 表示恢复
 */
void ai_reconnect_suppress(bool suppress);

/**
 * @brief 查询是否已调度重连
 *
 * @note 供 ai_book 保活逻辑避免在重连可能恢复链路时误判会话失效。
 *
 * @return 有待执行重连时返回 true，否则返回 false
 */
bool ai_reconnect_is_pending(void);

#ifdef __cplusplus
}
#endif
