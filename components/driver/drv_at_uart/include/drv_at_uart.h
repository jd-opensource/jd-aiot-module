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
 * The driver also owns an exclusive XMODEM transmit mode used to stream an
 * external-host (MCU) firmware image over UART1. While in XMODEM mode the RX task
 * drives the transfer state machine and all AT sends are suppressed, so the two
 * never interleave on the wire. The cloud-side orchestration lives in
 * svc_iot_cloud (iot_xmodem_ota); this driver just provides the transport.
 *
 * A raw-passthrough seam (drv_at_uart_set_raw_passthrough / usj_write_raw) lets
 * the owning service bridge the native-USB link to the US673 for local flashing
 * (see the US673 LOTA bridge in drv_us673.h).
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
 *         with rsp_action_id arrives, or with payload == NULL and len == 0 if the
 *         command times out. Callers that pass owned user_data must release it in
 *         this callback so the timeout path cannot leak.
 *
 * @param[in]  payload    Response payload (valid only during the call), or NULL on timeout
 * @param[in]  len        Response payload length, or 0 on timeout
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
 * @note   Enqueued to the TX task. If rsp_cb is non-NULL it is invoked exactly
 *         once: when a frame with rsp_action_id arrives (payload/len), or with
 *         (NULL, 0) when the command times out.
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
 * @note   Suppressed (returns false) while an XMODEM transfer is in progress, so
 *         an unsolicited AT frame cannot corrupt the XMODEM byte stream.
 *
 * @return true if sent; false on bad length or while in XMODEM mode
 */
bool drv_at_uart_raw_send(uint16_t action_id, const uint8_t *payload, uint16_t len);

/**
 * @brief  Block until all queued TX bytes have physically left the AT UART
 *
 * @note   drv_at_uart_raw_send() only copies the frame into the driver's TX ring
 *         and returns; the bytes are still shifting out on the wire. Call this
 *         when the caller must guarantee a just-sent frame is fully transmitted
 *         before something halts the UART clock — e.g. before esp_deep_sleep_start()
 *         so the SLEEP response isn't truncated mid-frame. Blocks the calling task.
 */
void drv_at_uart_flush_tx(void);

/**
 * @brief  XMODEM transfer completion callback
 *
 * @note   Invoked once on the RX task when a transfer that entered via
 *         drv_at_uart_enter_xmodem_mode() reaches its terminal state (the driver
 *         has already left XMODEM mode by then). Lets the cloud layer report the
 *         OTA result without the driver depending on it (dependency inversion).
 *
 * @param[in]  success  true if the image was delivered, false on transfer failure
 * @param[in]  ctx      The ctx from drv_at_uart_set_xmodem_done_cb()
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
 * @note   Opens @p fireware_path and sets up the XMODEM transmitter, but leaves
 *         the driver in AT mode so the caller can still send the start-response
 *         frame. Pair with drv_at_uart_xmodem_commit(): prepare -> send response
 *         -> commit. If prepare fails, stay in AT mode and tell the host the
 *         start failed. Undo a successful prepare that you will not commit with
 *         drv_at_uart_xmodem_abort().
 *
 * @param[in]  fireware_path  Absolute path to the image (e.g. under /mcu)
 * @param[in]  fireware_size  Image size in bytes
 *
 * @return
 *       - ESP_OK               Transmitter ready; call commit next
 *       - ESP_ERR_INVALID_STATE Not initialised, or already in XMODEM mode
 *       - ESP_FAIL             File open / transmitter setup failed (stays in AT mode)
 */
esp_err_t drv_at_uart_xmodem_prepare(const char *fireware_path, size_t fireware_size);

/**
 * @brief  Commit a prepared XMODEM transfer and take over the UART
 *
 * @note   Waits for UART1 TX to drain (so the start-response frame is fully on
 *         the wire), flushes RX, and switches the RX task into exclusive transfer
 *         mode. AT sends are suppressed until the transfer ends, at which point
 *         the completion callback fires and the driver returns to AT mode. Only
 *         valid after a successful drv_at_uart_xmodem_prepare().
 */
void drv_at_uart_xmodem_commit(void);

/**
 * @brief  Abort a prepared-but-not-committed XMODEM transfer
 *
 * @note   Closes the file / transmitter opened by drv_at_uart_xmodem_prepare()
 *         when the caller decides not to commit. No-op if nothing is prepared.
 */
void drv_at_uart_xmodem_abort(void);

/* ── US673 LOTA bridge (raw passthrough) ─────────────────────────────────────
 *
 * For bridging a PC firmware tool to the US673 over the native USB link: while
 * active, the USB-JTAG RX task stops AT-framing and forwards raw PC bytes to a
 * registered sink (the US673 driver's UART2). The reverse direction is handled
 * by the US673 driver writing to drv_at_uart_usj_write_raw(). The owning service
 * wires both, keeping each driver dependent only on app_core.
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
