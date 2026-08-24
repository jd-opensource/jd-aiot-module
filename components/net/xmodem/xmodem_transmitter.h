#ifndef __XMODEM_TRANSMITTER_H__
#define __XMODEM_TRANSMITTER_H__


#include <stdint.h>

typedef enum {
    XMODEM_TRANSMIT_INITIAL,
    XMODEM_TRANSMIT_WAIT_FOR_C,
    XMODEM_TRANSMIT_WAIT_FOR_C_ACK,
    XMODEM_TRANSMIT_WRITE_BLOCK_FAILED,
    XMODEM_TRANSMIT_ABOUT_TRANSFER,
    XMODEM_TRANSMIT_WRITE_BLOCK,
    XMODEM_TRANSMIT_C_ACK_RECEIVED,
    XMODEM_TRANSMIT_COMPLETE,
    XMODEM_TRANSMIT_WRITE_EOT,
    XMODEM_TRANSMIT_WAIT_FOR_EOT_ACK,
    XMODEM_TRANSMIT_TIMEOUT_EOT,
    XMODEM_TRANSMIT_WRITE_BLOCK_TIMEOUT,
    XMODEM_TRANSMIT_WRITE_ETB,
    XMODEM_TRANSMIT_WAIT_FOR_ETB_ACK,
    XMODEM_TRANSMIT_TIMEOUT_ETB,
    XMODEM_TRANSMIT_WAIT_WRITE_BLOCK,
    XMODEM_TRANSMIT_UNKNOWN
} xmodem_transmit_status_t;

typedef void* xmodem_handle_t;

xmodem_transmit_status_t xmodem_transmit_state(xmodem_handle_t handle);

/**
 * @brief  Create a transmitter
 * @param[in] size       Total payload bytes to transmit (rounded up to whole
 *                       blocks by the caller; must be > 0)
 * @param[in] block_size Block size in bytes: XMODEM_BLOCK_SIZE (128) or
 *                       XMODEM_BLOCK_SIZE_1K (1024, uses STX preamble)
 * @return  Handle, or NULL on bad argument / OOM
 */
xmodem_handle_t xmodem_transmit_create(uint32_t size, uint32_t block_size);
void xmodem_transmit_destroy(xmodem_handle_t handle);
int xmodem_transmit_process(xmodem_handle_t handle, uint32_t current_time);

typedef int (*xmodem_transmit_write_cb_t)(const uint32_t requested_size, uint8_t *buffer, uint8_t *write_status);
void xmodem_transmitter_set_callback_write(xmodem_handle_t handle, xmodem_transmit_write_cb_t cb);

typedef int (*xmodem_transmit_read_cb_t)(const uint32_t requested_size, uint8_t *buffer, uint32_t *returned_size);
void xmodem_transmitter_set_callback_read(xmodem_handle_t handle, xmodem_transmit_read_cb_t cb);

typedef int (*is_inbound_empty_cb_t)(void);
void xmodem_transmitter_set_callback_is_inbound_empty(xmodem_handle_t handle, is_inbound_empty_cb_t cb);
typedef int (*is_outbound_full_cb_t)(void);
void xmodem_transmitter_set_callback_is_outbound_full(xmodem_handle_t handle, is_outbound_full_cb_t cb);

typedef enum {
    XMODEM_BLOCK_ERROR = -1,
    XMODEM_BLOCK_READY = 0,
    XMODEM_BLOCK_PENDING = 1,
} xmodem_block_result_t;

typedef int (*xmodem_transmit_get_block_cb_t)(const uint32_t position, uint8_t *buffer, size_t buffer_size);
void xmodem_transmitter_set_callback_get_buffer(xmodem_handle_t handle, xmodem_transmit_get_block_cb_t cb);



#endif