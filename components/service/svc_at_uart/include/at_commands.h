/* AT 控制面命令表（svc_at_uart 内部接口）。 */

#pragma once

#include <stdint.h>

#include "drv_at_uart.h"

#ifdef __cplusplus
extern "C"
{
#endif

void at_commands_set_spec_handler(at_uart_async_cb_t cb, void *ctx);

void at_commands_set_ota_handler(at_uart_async_cb_t cb, void *ctx);

void at_commands_set_dialogue_handler(at_uart_async_cb_t cb, void *ctx);

void at_commands_dispatch(uint16_t action_id, const uint8_t *payload, uint16_t len);

#ifdef __cplusplus
}
#endif
