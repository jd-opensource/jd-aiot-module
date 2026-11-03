/* AT UART 服务公共接口：独占 drv_at_uart，并为其他服务注册命令回调。 */

#pragma once

#include "app_service.h"
#include "drv_at_uart.h"

#ifdef __cplusplus
extern "C"
{
#endif

const app_service_t *svc_at_uart_service(void);

void svc_at_uart_set_spec_handler(at_uart_async_cb_t cb, void *ctx);

void svc_at_uart_set_ota_handler(at_uart_async_cb_t cb, void *ctx);

void svc_at_uart_set_dialogue_handler(at_uart_async_cb_t cb, void *ctx);

#ifdef __cplusplus
}
#endif
