/*
 * svc_at_uart.h — control-plane UART service.
 *
 * Owns drv_at_uart and dispatches inbound control commands from the module /
 * MCU. The full command table (port of the legacy protocol.c) is a later
 * phase; this service currently brings up the transport and logs inbound
 * frames, providing the dispatch seam.
 */

#pragma once

#include "app_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Get this service's lifecycle descriptor for registration
 */
const app_service_t *svc_at_uart_service(void);

#ifdef __cplusplus
}
#endif
