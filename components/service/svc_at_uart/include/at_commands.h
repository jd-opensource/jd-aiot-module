/*
 * at_commands.h — AT 控制面命令表（svc_at_uart 内部接口）。
 * s_cmd_table 注册非产测入站命令，本服务负责的命令在此提供轻量处理器。
 */

#pragma once

#include <stdint.h>

#include "drv_at_uart.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 注册 MCU 主机上行物模型帧处理器。
 * @param[in] cb 异步帧处理器，传入 NULL 可清除。
 * @param[in] ctx 回传给处理器的上下文。
 * @return 无返回值。
 */
void at_commands_set_spec_handler(at_uart_async_cb_t cb, void *ctx);

/**
 * @brief 注册 MCU 主机 READ_OTA_START 请求处理器。
 * @param[in] cb 异步帧处理器，传入 NULL 可清除。
 * @param[in] ctx 回传给处理器的上下文。
 * @return 无返回值。
 */
void at_commands_set_ota_handler(at_uart_async_cb_t cb, void *ctx);

/**
 * @brief 注册对话及音频联动命令处理器。
 * @param[in] cb 异步帧处理器，传入 NULL 可清除。
 * @param[in] ctx 回传给处理器的上下文。
 * @return 无返回值。
 */
void at_commands_set_dialogue_handler(at_uart_async_cb_t cb, void *ctx);

/**
 * @brief 将一帧非产测入站 AT 数据分发给对应命令处理器。
 *
 * 在 drv_at_uart 接收任务中执行；处理器同步应答且不得阻塞。
 *
 * @param[in] action_id 帧动作 ID（REQ）。
 * @param[in] payload 帧载荷，仅在调用期间有效，可为 NULL。
 * @param[in] len 载荷长度。
 * @return 无返回值。
 */
void at_commands_dispatch(uint16_t action_id, const uint8_t *payload, uint16_t len);

#ifdef __cplusplus
}
#endif
