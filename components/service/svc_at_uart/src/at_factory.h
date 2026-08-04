/*
 * at_factory.h — factory / production-line AT commands (0x0Fxx).
 *
 * A separate translation unit from at_commands.c because these pull in Wi-Fi
 * (production-line takeover) and route US673 audio actions cross-domain, whereas
 * at_commands.c stays focused on the self-contained control-plane commands.
 */

#pragma once

#include <stdint.h>

#include "at_uart_service.h"   /* svc_at_uart_factory_ops_t */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Register the US673 action callbacks (invoked by 0x0F06/0F07/0F0B)
 *
 * @param[in]  ops  Callback set (copied), or NULL to clear
 * @param[in]  ctx  Opaque pointer passed back to each callback
 */
void at_factory_set_ops(const svc_at_uart_factory_ops_t *ops, void *ctx);

/**
 * @brief  Dispatch a factory command (action_id in the 0x0Fxx page)
 *
 * @note   Runs on a drv_at_uart RX task; sends its own AT response.
 */
void at_factory_dispatch(uint16_t action_id, const uint8_t *payload, uint16_t len);

#ifdef __cplusplus
}
#endif
