/*
 * drv_at_uart.h — AT-control protocol driver (UART1).
 *
 * The module / MCU control channel: framed "AT" packets over UART1 (115200)
 * with request/response matching. This driver owns the transport (framing,
 * checksum, RX assembly, TX with response wait); command semantics are supplied
 * by the owner via an async dispatch callback (dependency inversion).
 *
 * Frame layout (big-endian on the wire):
 *   'A' 'T' | version(2) | action_id(2) | payload_len(2) | payload | checksum(1)
 *
 * A USB-Serial-JTAG command mirror is also installed: AT frames sent over the
 * native USB (VID 303A) are parsed by the same path and dispatched via async_cb,
 * and replies are echoed back onto USB — so the control channel works with only
 * a USB cable, no UART1 adapter. Best-effort (disabled if the console owns the
 * USB-JTAG driver).
 *
 * NOT included here (deferred to later phases): XMODEM firmware transfer and the
 * US673 LOTA bridge.
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AT_UART_PAYLOAD_MAX  500   /*!< Max payload bytes per frame */

/**
 * @brief  Response callback for a command that expected a reply
 *
 * @param[in]  payload    Response payload (valid only during the call)
 * @param[in]  len        Response payload length
 * @param[in]  user_data  The user_data passed to drv_at_uart_send()
 */
typedef void (*at_uart_rsp_cb_t)(const uint8_t *payload, uint16_t len, void *user_data);

/**
 * @brief  Async dispatch callback for unsolicited / unmatched frames
 *
 * @param[in]  action_id  Frame action id
 * @param[in]  payload    Frame payload (valid only during the call)
 * @param[in]  len        Payload length
 * @param[in]  ctx        The ctx from drv_at_uart_config_t
 */
typedef void (*at_uart_async_cb_t)(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx);

/**
 * @brief  Driver configuration
 */
typedef struct {
    at_uart_async_cb_t async_cb;   /*!< Dispatch for unmatched frames; may be NULL */
    void              *ctx;        /*!< Passed to async_cb */
} drv_at_uart_config_t;

/**
 * @brief  Install UART1 and start the RX and TX tasks
 *
 * @param[in]  config  Dispatch config; may be NULL
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_STATE If already initialised
 *       - ESP_ERR_NO_MEM        If a buffer/queue/task could not be created
 *       - ESP_FAIL             If the UART driver failed to install
 */
esp_err_t drv_at_uart_init(const drv_at_uart_config_t *config);

/**
 * @brief  Send a command and (optionally) wait for a matching response
 *
 * @note   Enqueued to the TX task. If rsp_cb is non-NULL it is invoked when a
 *         frame with rsp_action_id arrives, or the command times out silently.
 *
 * @param[in]  action_id      Command action id
 * @param[in]  rsp_action_id  Action id of the expected response
 * @param[in]  payload        Payload bytes (may be NULL if len is 0)
 * @param[in]  len            Payload length (<= AT_UART_PAYLOAD_MAX)
 * @param[in]  timeout_ms     Response wait timeout
 * @param[in]  rsp_cb         Response callback, or NULL
 * @param[in]  user_data      Passed back to rsp_cb
 *
 * @return true if enqueued; false on bad length or full queue
 */
bool drv_at_uart_send(uint16_t action_id, uint16_t rsp_action_id, const uint8_t *payload,
                      uint16_t len, uint32_t timeout_ms, at_uart_rsp_cb_t rsp_cb, void *user_data);

/**
 * @brief  Send a fire-and-forget frame (no response tracking)
 *
 * @return true if sent; false on bad length
 */
bool drv_at_uart_raw_send(uint16_t action_id, const uint8_t *payload, uint16_t len);

#ifdef __cplusplus
}
#endif
