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
#include "drv_at_uart.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Get this service's lifecycle descriptor for registration
 */
const app_service_t *svc_at_uart_service(void);

/**
 * @brief  Register a handler for object-model uplink frames from the MCU host.
 *
 * @note   Dependency-injection seam: svc_iot_cloud owns the object-model bridge
 *         (it needs the xcp_client handle), but the frames arrive on this UART.
 *         Registered once at init. Inbound PROP_CHANGE/EVENT_TRIGGER/PROP_NOTIFY
 *         report frames (0x0301/0x0302/0x0303) are routed to @p cb instead of
 *         the local command table. Passing NULL clears the handler.
 *
 * @param[in]  cb   Handler invoked on the drv_at_uart RX task, or NULL
 * @param[in]  ctx  Opaque pointer passed back to @p cb
 */
void svc_at_uart_set_spec_handler(at_uart_async_cb_t cb, void *ctx);

/**
 * @brief  Register a handler for the READ_OTA_START request from the MCU host.
 *
 * @note   Dependency-injection seam mirroring the spec handler: the XMODEM-OTA
 *         orchestration lives in svc_iot_cloud (it needs the OTA params and the
 *         xmodem transport), but the request arrives on this UART. When the host
 *         sends READ_OTA_START (0x0802) it is routed to @p cb instead of the
 *         local command table. Passing NULL clears the handler.
 *
 * @param[in]  cb   Handler invoked on the drv_at_uart RX task, or NULL
 * @param[in]  ctx  Opaque pointer passed back to @p cb
 */
void svc_at_uart_set_ota_handler(at_uart_async_cb_t cb, void *ctx);

/**
 * @brief  Register a handler for dialogue / audio-linkage command frames.
 *
 * @note   Dependency-injection seam mirroring the spec/OTA handlers: the dialogue
 *         and audio-control commands (DIALOGUE_STATUS 0x0405, AUDIO_INTERUPTION
 *         0x0406, MIC_ENABLE 0x0409, AUDIO_STOP 0x040a, TTS_ENABLE 0x040b,
 *         TEXT2SPEECH 0x040E) arrive on this UART but act on the AI dialog session
 *         state owned by svc_ai_cloud. When any of them arrives it is routed to
 *         @p cb instead of the local command table; the handler sends its own AT
 *         response. Passing NULL clears the handler.
 *
 * @param[in]  cb   Handler invoked on the drv_at_uart RX task, or NULL
 * @param[in]  ctx  Opaque pointer passed back to @p cb
 */
void svc_at_uart_set_dialogue_handler(at_uart_async_cb_t cb, void *ctx);

/**
 * @brief  Factory (0x0Fxx) US673 action callbacks
 *
 * @note   Dependency-injection seam like the spec/OTA handlers: the factory
 *         audio-test / prompt / passthrough commands arrive on this UART but
 *         drive the US673, which svc_audio owns. svc_audio registers these; the
 *         factory command handlers invoke them and send the AT response
 *         themselves (keeping AT framing on this side of the seam). Each audio
 *         op returns 0 on success, non-zero on failure.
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
