/* AI 对话 WebSocket 客户端：管理签名连接、链路状态和消息发送。 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 打开 AI 对话 WebSocket，必要时创建客户端。
 *
 * @note 调用会阻塞，仅由服务任务调用；链路结果通过 app_event 通知。
 *
 * @return ESP_OK 表示已连接或已启动连接；失败时返回状态或底层错误码。
 */
esp_err_t ai_ws_client_connect(void);

/**
 * @brief 关闭 AI 对话 WebSocket。
 *
 * @return 客户端存在时返回关闭结果，否则返回 ESP_ERR_INVALID_STATE。
 */
esp_err_t ai_ws_client_disconnect(void);

/**
 * @brief 查询 AI 对话 WebSocket 当前是否已连接。
 *
 * @return 客户端存在且已连接时为 true，否则为 false。
 */
bool ai_ws_client_is_connected(void);

/**
 * @brief 查询连接请求是否正在进行或连接是否已建立。
 *
 * @return 连接请求已启动且尚未终止时为 true，否则为 false。
 */
bool ai_ws_client_is_active(void);

/**
 * @brief 发送一条二进制 Opus 上行消息。
 *
 * @note 内部串行发送，可能阻塞；不得从 esp_timer 回调调用。
 *
 * @param[in] data 待发送数据缓冲区，同步发送期间由调用方持有。
 * @param[in] len 待发送字节数，必须大于 0。
 *
 * @return ESP_OK 表示完整发送，参数、连接状态或发送异常时返回对应错误码。
 */
esp_err_t ai_ws_client_send_bin(const uint8_t *data, int len);

/**
 * @brief 发送一条 UTF-8 文本控制或 JSON 消息。
 *
 * @note 线程和阻塞约束同 ai_ws_client_send_bin()。
 *
 * @param[in] text 待发送文本缓冲区，同步发送期间由调用方持有。
 * @param[in] len 待发送字节数，必须大于 0。
 *
 * @return ESP_OK 表示完整发送，参数、连接状态或发送异常时返回对应错误码。
 */
esp_err_t ai_ws_client_send_text(const char *text, int len);

#ifdef __cplusplus
}
#endif
