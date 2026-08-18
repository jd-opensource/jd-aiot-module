/*
 * drv_at_uart.h — AT-control protocol driver (UART1, 115200).
 *
 * Owns the transport (framing/checksum/RX assembly/TX with response wait);
 * command semantics come from an owner async dispatch callback.
 * Frame: 'A' 'T' | ver(2) | action_id(2) | payload_len(2) | payload | chksum(1).
 * Also owns: USB-JTAG mirror, exclusive XMODEM TX mode, US673 LOTA passthrough.
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AT_UART_PAYLOAD_MAX  500   /*!< Max payload bytes per frame */

/**
 * @brief  Response callback for a command that expected a reply
 *
 * @note   Invoked exactly once per send: with the response payload when a frame
 *         with rsp_action_id arrives, or with (NULL, 0) on timeout. Callers
 *         owning user_data must release it here so the timeout path cannot leak.
 */
typedef void (*at_uart_rsp_cb_t)(const uint8_t *payload, uint16_t len, void *user_data);

/**
 * @brief  Optional last-moment eligibility check for a queued command
 *
 * @note   Runs on the AT TX task immediately before writing the frame. Returning
 *         false cancels the command and completes rsp_cb with (NULL, 0).
 */
typedef bool (*at_uart_pre_send_cb_t)(void *user_data);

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
 * @return  ESP_OK, ESP_ERR_INVALID_STATE, ESP_ERR_NO_MEM, or ESP_FAIL
 */
esp_err_t drv_at_uart_init(const drv_at_uart_config_t *config);

/**
 * @brief  Send a command and (optionally) wait for a matching response
 *
 * @note   rsp_cb is invoked exactly once: on a matching rsp_action_id frame,
 *         or with (NULL, 0) on timeout.
 *
 * @return  true if enqueued; false on bad length or full queue
 */
bool drv_at_uart_send(uint16_t action_id, uint16_t rsp_action_id, const uint8_t *payload,
                      uint16_t len, uint32_t timeout_ms, at_uart_rsp_cb_t rsp_cb, void *user_data);

/**
 * @brief  Send a command only if @p pre_send still allows it at TX time
 *
 * @note   Same response contract as drv_at_uart_send(). If the queued command is
 *         cancelled by @p pre_send, rsp_cb is invoked once with (NULL, 0).
 */
bool drv_at_uart_send_guarded(uint16_t action_id, uint16_t rsp_action_id,
                              const uint8_t *payload, uint16_t len,
                              uint32_t timeout_ms, at_uart_pre_send_cb_t pre_send,
                              at_uart_rsp_cb_t rsp_cb, void *user_data);

/**
 * @brief  Send a fire-and-forget frame (no response tracking)
 *
 * @note   Suppressed (returns false) while an XMODEM transfer is in progress,
 *         so an unsolicited AT frame cannot corrupt the XMODEM byte stream.
 *
 * @return  true if sent; false on bad length or while in XMODEM mode
 */
bool drv_at_uart_raw_send(uint16_t action_id, const uint8_t *payload, uint16_t len);

/**
 * @brief  Block until all queued TX bytes have left the AT UART
 *
 * @note   raw_send() only copies into the TX ring; call this when a just-sent
 *         frame must be fully on the wire before the UART clock halts (e.g.
 *         before esp_deep_sleep_start(), so the SLEEP response isn't truncated).
 */
void drv_at_uart_flush_tx(void);

/**
 * @brief  XMODEM transfer completion callback
 *
 * @note   Invoked once on the RX task when the transfer reaches its terminal
 *         state (the driver has already left XMODEM mode by then); lets the
 *         cloud layer report the OTA result (dependency inversion).
 */
typedef void (*at_uart_xmodem_done_cb_t)(bool success, void *ctx);

/**
 * @brief  Register the XMODEM completion callback
 *
 * @param[in]  cb   Completion handler, or NULL to clear
 * @param[in]  ctx  Opaque pointer passed back to @p cb
 */
void drv_at_uart_set_xmodem_done_cb(at_uart_xmodem_done_cb_t cb, void *ctx);

/**
 * @brief  Prepare an XMODEM transfer without yet taking over the UART
 *
 * @note   Opens the image and arms the transmitter but stays in AT mode, so the
 *         caller can still send the start-response frame, then commit. Undo a
 *         prepare you will not commit with drv_at_uart_xmodem_abort().
 *
 * @param[in]  fireware_path   Image file (read on demand)
 * @param[in]  fireware_size   Image size in bytes
 * @param[in]  block_size      XMODEM_BLOCK_SIZE (128) or XMODEM_BLOCK_SIZE_1K (1024)
 *
 * @return  ESP_OK (call commit next), ESP_ERR_INVALID_STATE, or ESP_FAIL (stays in AT mode)
 */
esp_err_t drv_at_uart_xmodem_prepare(const char *fireware_path, size_t fireware_size, size_t block_size);

/**
 * @brief  Streaming block-source callback for a prepared XMODEM transfer
 *
 * @note   Fills @p buffer with @p len bytes (padding a final partial block with
 *         CTRL_Z as XMODEM requires) and returns 0; returns non-zero to abort
 *         the transfer (source failure, e.g. a download error). May block
 *         (bounded) waiting for data; runs on the UART1 RX task.
 *
 * @param[in]  offset   Byte position of the block in the image
 * @param[out] buffer   Block buffer to fill
 * @param[in]  len      Bytes to fill (always a whole block)
 * @param[in]  ctx      Opaque context from prepare_stream
 * @return 0 on success, non-zero on failure
 */
typedef int (*at_uart_xmodem_stream_cb_t)(uint32_t offset, uint8_t *buffer, size_t len, void *ctx);

/**
 * @brief  Prepare an XMODEM transfer sourcing blocks from a callback
 *
 * @note   Same prepare/commit/abort contract as drv_at_uart_xmodem_prepare(),
 *         but no file is opened: each block is pulled through @p cb. Used for
 *         upgrade passthrough (firmware too large for a local partition:
 *         blocks are streamed straight from the network download).
 *
 * @param[in]  fireware_size   Image size in bytes
 * @param[in]  block_size      XMODEM_BLOCK_SIZE (128) or XMODEM_BLOCK_SIZE_1K (1024)
 * @param[in]  cb              Block source; NULL disables the streaming path
 * @param[in]  ctx             Passed back to @p cb
 *
 * @return  ESP_OK (call commit next), ESP_ERR_INVALID_STATE, or ESP_FAIL (stays in AT mode)
 */
esp_err_t drv_at_uart_xmodem_prepare_stream(size_t fireware_size, size_t block_size,
                                            at_uart_xmodem_stream_cb_t cb, void *ctx);

/**
 * @brief  Commit a prepared XMODEM transfer and take over the UART
 *
 * @note   Drains TX (start-response fully on the wire), flushes RX, switches the
 *         RX task into exclusive transfer mode; AT sends are suppressed until
 *         the completion callback fires. Only valid after a successful prepare.
 */
void drv_at_uart_xmodem_commit(void);

/**
 * @brief  Abort a prepared-but-not-committed XMODEM transfer
 *
 * @note   Closes the transmitter opened by prepare(); no-op if nothing is prepared.
 */
void drv_at_uart_xmodem_abort(void);

/* ── US673 LOTA bridge (raw passthrough) ─────────────────────────────────────
 *
 * Bridges a PC firmware tool to the US673 over the native USB link: while
 * active, the USB-JTAG RX task forwards raw PC bytes to a sink (the US673
 * driver's UART2); the reverse direction is the US673 driver writing to
 * drv_at_uart_usj_write_raw(). The owning service wires both.
 */

/**
 * @brief  Predicate: is raw passthrough currently active?
 */
typedef bool (*drv_at_uart_raw_active_cb_t)(void);

/**
 * @brief  Sink for raw PC bytes while passthrough is active
 */
typedef void (*drv_at_uart_raw_sink_cb_t)(const uint8_t *data, int len);

/**
 * @brief  Register the raw-passthrough predicate and byte sink
 *
 * @param[in]  active  Returns true to route USB-JTAG bytes raw to @p sink; NULL disables
 * @param[in]  sink    Receives the raw PC bytes; NULL disables
 */
void drv_at_uart_set_raw_passthrough(drv_at_uart_raw_active_cb_t active, drv_at_uart_raw_sink_cb_t sink);

/**
 * @brief  Write raw bytes straight to USB-JTAG (US673->PC bridge direction)
 *
 * @note   No AT framing. No-op if the USB-JTAG mirror is not installed.
 *
 * @param[in]  data  Bytes to write
 * @param[in]  len   Byte count
 */
void drv_at_uart_usj_write_raw(const uint8_t *data, int len);

#ifdef __cplusplus
}
#endif
