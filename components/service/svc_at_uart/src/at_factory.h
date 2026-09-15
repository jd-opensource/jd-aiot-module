/*
 * at_factory.h — 产测 AT 命令（0x0Fxx）。
 * 此类命令会接管 Wi-Fi 并控制 US673 音频，因此与 at_commands.c 分离。
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 分发 0x0Fxx 范围内的产测命令。
 *
 * 在 drv_at_uart 接收任务中执行，并自行发送 AT 响应。
 *
 * @param[in] action_id 产测命令动作 ID。
 * @param[in] payload 命令载荷，仅在调用期间有效，可为 NULL。
 * @param[in] len 命令载荷长度。
 * @return 无返回值。
 */
void at_factory_dispatch(uint16_t action_id, const uint8_t *payload, uint16_t len);

#ifdef __cplusplus
}
#endif
