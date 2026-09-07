/*
 * AI 对话 WebSocket 客户端生命周期：延迟创建、签名 URL 连接，并通过 app_event
 * 总线发布链路状态事件。ai_ws_client_connect() 会阻塞，只能由服务任务调用，
 * 不得从事件总线处理器调用。
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 打开 AI 对话 WebSocket，必要时延迟创建客户端
 *
 * @note 从 NVS 读取凭据，构造签名鉴权 URL 并启动客户端；链路状态通过
 *       app_event 送达。要求已配置 botid。
 *
 * @return ESP_OK 表示请求已发起（结果由 app_event 通知）；也可能返回
 *         ESP_ERR_INVALID_STATE、ESP_FAIL 或 set_uri/start 的错误码
 */
esp_err_t ai_ws_client_connect(void);

/**
 * @brief 关闭已打开的 AI 对话 WebSocket
 *
 * @return
 *       - ESP_OK                 已请求关闭
 *       - ESP_ERR_INVALID_STATE  客户端不存在
 */
esp_err_t ai_ws_client_disconnect(void);

/**
 * @brief 查询 AI 对话 WebSocket 当前是否已连接
 *
 * @return 客户端存在且已连接时为 true，否则为 false
 */
bool ai_ws_client_is_connected(void);

/**
 * @brief 查询连接请求是否正在进行或连接是否已建立
 *
 * @note 从成功启动到下一个终止事件期间为 true。应使用此接口而非
 *       ai_ws_client_is_connected() 抑制重复重连请求。
 *
 * @return 正在连接或已连接时为 true，空闲或断开时为 false
 */
bool ai_ws_client_is_active(void);

/**
 * @brief 通过 AI 对话 WebSocket 发送一条二进制 Opus 上行消息
 * @note 内部串行化，无需应用层加锁；可能等待发送锁及底层传输，
 *       不得从 esp_timer 回调调用。
 * @param[in] data 待发送缓冲区，同步发送期间由调用方持有
 * @param[in] len  待发送字节数，必须大于 0
 * @return ESP_OK、ESP_ERR_INVALID_ARG、ESP_ERR_INVALID_STATE 或 ESP_FAIL
 */
esp_err_t ai_ws_client_send_bin(const uint8_t *data, int len);

/**
 * @brief 通过 AI 对话 WebSocket 发送一条 UTF-8 文本控制/JSON 消息
 *
 * @note 线程与阻塞约束同 ai_ws_client_send_bin()。
 *
 * @param[in] text 以 NUL 结尾或由长度限定的文本，由调用方持有
 * @param[in] len  待发送字节数，必须大于 0
 *
 * @return 同 ai_ws_client_send_bin()
 */
esp_err_t ai_ws_client_send_text(const char *text, int len);

#ifdef __cplusplus
}
#endif
