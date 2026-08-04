/*
 * at_uart_service.h — AT UART service public API.
 * Owns drv_at_uart; exposes registration seams for commands owned by other
 * services. Command tables live in at_commands.c and at_factory.c.
 */

#pragma once

#include "app_service.h"
#include "drv_at_uart.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Get this service's lifecycle descriptor for registration
 */
const app_service_t *svc_at_uart_service(void);

/**
 * @brief Register a handler for object-model uplink frames from the MCU host.
 * @note  DI seam: svc_iot_cloud owns the bridge, but the frames arrive here.
 *        PROP_CHANGE/EVENT_TRIGGER/PROP_NOTIFY (0x0301-0x0303) route to @p cb.
 *        NULL clears the handler.
 * @param[in] cb  Handler invoked on the drv_at_uart RX task, or NULL
 * @param[in] ctx Opaque pointer passed back to @p cb
 */
void svc_at_uart_set_spec_handler(at_uart_async_cb_t cb, void *ctx);

/**
 * @brief Register a handler for the READ_OTA_START request from the MCU host.
 * @note  DI seam like the spec handler; READ_OTA_START (0x0802) routes to @p cb.
 *        NULL clears the handler.
 * @param[in] cb  Handler invoked on the drv_at_uart RX task, or NULL
 * @param[in] ctx Opaque pointer passed back to @p cb
 */
void svc_at_uart_set_ota_handler(at_uart_async_cb_t cb, void *ctx);

/**
 * @brief Register a handler for dialogue / audio-linkage command frames.
 * @note  DI seam: dialogue/audio commands (0x0405/0x0406/0x0409/0x040a/0x040b/
 *        0x040E) route to @p cb, which sends its own AT response. NULL clears.
 * @param[in] cb  Handler invoked on the drv_at_uart RX task, or NULL
 * @param[in] ctx Opaque pointer passed back to @p cb
 */
void svc_at_uart_set_dialogue_handler(at_uart_async_cb_t cb, void *ctx);

/**
 * @brief Factory (0x0Fxx) US673 action callbacks.
 * @note  DI seam like the spec/OTA handlers: factory audio/prompt/passthrough
 *        arrive on this UART but drive the US673, owned by svc_audio. Each op
 *        returns 0 on success, non-zero on failure.
 */
typedef struct {
    int  (*factory_audio)(int mode, void *ctx);       /*!< 0=off/1=1kHz/2=silence/3=loopback */
    int  (*play_prompt)(const char *uri, void *ctx);  /*!< play a prompt by uri */
    void (*us673_passthrough)(void *ctx);             /*!< enter US673 LOTA bridge */
    void (*set_dialogue_mode)(int mode, void *ctx);   /*!< 0=single-turn(half-duplex)/1=multi-turn(full-duplex) */
} svc_at_uart_factory_ops_t;

/**
 * @brief  Register the factory US673 action callbacks
 *
 * @param[in]  ops  Callback set (copied), or NULL to clear
 * @param[in]  ctx  Opaque pointer passed back to each callback
 */
void svc_at_uart_set_factory_ops(const svc_at_uart_factory_ops_t *ops, void *ctx);

#ifdef __cplusplus
}
#endif
