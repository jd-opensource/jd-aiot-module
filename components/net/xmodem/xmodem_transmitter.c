#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "xmodem.h"
#include "xmodem_transmitter.h"

#define TRANSFER_ACK_TIMEOUT            6000
#define TRANSFER_EOT_TIMEOUT            10000
#define TRANSFER_ETB_TIMEOUT            10000
#define WRITE_BLOCK_TIMEOUT             60000
#define WRITE_BLOCK_MAX_RETRIES         5
#define WRITE_EOT_MAX_RETRIES           5
#define WRITE_ETB_MAX_RETRIES           5


typedef struct {
    xmodem_transmit_status_t state;

    /* Transfer state */
    uint32_t payload_size;
    uint32_t payload_pos;
    uint8_t packet_id;

    /* Packet geometry: XMODEM_BLOCK_SIZE (SOH) or XMODEM_BLOCK_SIZE_1K (STX) */
    uint32_t block_size;

    /* Current packet */
    xmodem_packet_t packet;
    uint8_t data_buffer[XMODEM_BLOCK_SIZE_1K];

    /* Control */
    uint8_t inbound;
    uint8_t ctrl;
    uint8_t write_success;

    uint32_t write_block_timer;
    uint8_t write_block_retries;
    uint8_t write_eot_retries;
    uint8_t write_etb_retries;
    bool allow_late_ack;


    /* Callbacks */
    xmodem_transmit_write_cb_t  write_cb;
    xmodem_transmit_read_cb_t   read_cb;
    xmodem_transmit_get_block_cb_t    get_block_cb;
    is_inbound_empty_cb_t       is_inbound_empty_cb;
    is_outbound_full_cb_t       is_outbound_full_cb;
} xmodem_ctx_t;

xmodem_transmit_status_t xmodem_transmit_state(xmodem_handle_t handle)
{
    xmodem_ctx_t *ctx = (xmodem_ctx_t *)handle;
    if (!ctx) {
        printf("xmodem_transmit_state: invalid handle");
        return XMODEM_TRANSMIT_UNKNOWN;   
    }
    return ctx->state;
}

xmodem_handle_t xmodem_transmit_create(uint32_t size, uint32_t block_size)
{
    if (size == 0) {
        return NULL;
    }
    if (block_size != XMODEM_BLOCK_SIZE && block_size != XMODEM_BLOCK_SIZE_1K) {
        printf("xmodem_transmit_create: invalid block_size %u", (unsigned)block_size);
        return NULL;
    }

    xmodem_ctx_t *ctx = calloc(1, sizeof(xmodem_ctx_t));
    if (!ctx) {
        return NULL;
    }

    ctx->payload_size = size;
    ctx->block_size = block_size;
    ctx->packet_id = 1;
    ctx->state = XMODEM_TRANSMIT_INITIAL;

    return (xmodem_handle_t)ctx;
}

void xmodem_transmit_destroy(xmodem_handle_t handle)
{
    if (!handle) {
        printf("xmodem_transmit_destroy: invalid handle");
        return;
    }
    free(handle);
}

void xmodem_transmitter_set_callback_write(xmodem_handle_t handle, xmodem_transmit_write_cb_t cb)
{
    xmodem_ctx_t *ctx = (xmodem_ctx_t *)handle;
    if (ctx) {
        ctx->write_cb = cb;
    }
}
void xmodem_transmitter_set_callback_read(xmodem_handle_t handle, xmodem_transmit_read_cb_t cb)
{
    xmodem_ctx_t *ctx = (xmodem_ctx_t *)handle;
    if (ctx) {
        ctx->read_cb = cb;
    }
}
void xmodem_transmitter_set_callback_get_buffer(xmodem_handle_t handle, xmodem_transmit_get_block_cb_t cb)
{
    xmodem_ctx_t *ctx = (xmodem_ctx_t *)handle;
    if (ctx) {
        ctx->get_block_cb = cb;
    }
}
void xmodem_transmitter_set_callback_is_outbound_full(xmodem_handle_t handle, is_outbound_full_cb_t cb)
{
    xmodem_ctx_t *ctx = (xmodem_ctx_t *)handle;
    if (ctx) {
        ctx->is_outbound_full_cb = cb;
    }
}
void xmodem_transmitter_set_callback_is_inbound_empty(xmodem_handle_t handle, is_inbound_empty_cb_t cb)
{
    xmodem_ctx_t *ctx = (xmodem_ctx_t *)handle;
    if (ctx) {
        ctx->is_inbound_empty_cb = cb;
    }
}

static void xmodem_abort(xmodem_ctx_t *ctx)
{
    uint8_t cancel[2] = {CAN, CAN};
    ctx->write_cb(sizeof(cancel), cancel, &ctx->write_success);
    ctx->state = XMODEM_TRANSMIT_ABOUT_TRANSFER;
}

static void xmodem_accept_ack(xmodem_ctx_t *ctx)
{
    ctx->packet_id = (ctx->packet_id == 0xFF) ? 0x01 : ctx->packet_id + 1;
    ctx->payload_pos += ctx->block_size;
    ctx->allow_late_ack = false;
    ctx->state = XMODEM_TRANSMIT_C_ACK_RECEIVED;
}

int xmodem_transmit_process(xmodem_handle_t handle, uint32_t current_time)
{
    xmodem_ctx_t *ctx = (xmodem_ctx_t *)handle;
    uint32_t returned_size = 0;
    int block_result = XMODEM_BLOCK_READY;

    if (!ctx) {
        printf("xmodem_transmit_process: invalid handle");
        return -1;
    }
    switch (ctx->state) {
    case XMODEM_TRANSMIT_INITIAL:
        ctx->packet_id = 1;
        ctx->payload_pos = 0;
        ctx->write_block_retries = 0;
        ctx->write_eot_retries = 0;
        ctx->write_etb_retries = 0;
        ctx->allow_late_ack = false;
        ctx->write_block_timer = current_time;
        ctx->state = XMODEM_TRANSMIT_WAIT_FOR_C;
        break;
    case XMODEM_TRANSMIT_WAIT_FOR_C:
        if (current_time - ctx->write_block_timer >= WRITE_BLOCK_TIMEOUT) {
            xmodem_abort(ctx);
            break;
        }
        if (!ctx->is_inbound_empty_cb()) {
            ctx->read_cb(1, &ctx->inbound, &returned_size);
            if (!returned_size) {
                break;
            }
            if (ctx->inbound == CRC16) {
                printf("xmodem_transmit_process: CRC16\n");
                ctx->state = XMODEM_TRANSMIT_WRITE_BLOCK;
                ctx->write_block_timer = current_time;
            } else {
                printf("xmodem_transmit_process: unexpected start byte 0x%02X\n", ctx->inbound);
                xmodem_abort(ctx);
            }
        }
        break;
    case XMODEM_TRANSMIT_WRITE_BLOCK:
        if (!ctx->is_inbound_empty_cb()) {
            ctx->read_cb(1, &ctx->inbound, &returned_size);
            if (returned_size && ctx->inbound == ACK && ctx->allow_late_ack) {
                xmodem_accept_ack(ctx);
                break;
            }
            if (returned_size && ctx->inbound != CRC16 && ctx->inbound != NACK) {
                printf("xmodem_transmit_process: peer stopped, byte=0x%02X\n", ctx->inbound);
                xmodem_abort(ctx);
                break;
            }
        }
        if (current_time - ctx->write_block_timer > WRITE_BLOCK_TIMEOUT) {
            xmodem_abort(ctx);
            break;
        }
        ctx->packet.preamble = (ctx->block_size == XMODEM_BLOCK_SIZE_1K) ? STX : SOH;
        ctx->packet.id = ctx->packet_id;
        ctx->packet.id_complement = 0xFF - ctx->packet_id;
        block_result = ctx->get_block_cb(ctx->payload_pos, ctx->data_buffer, ctx->block_size);
        if (block_result == XMODEM_BLOCK_PENDING) {
            break;
        }
        if (block_result != XMODEM_BLOCK_READY) {
            xmodem_abort(ctx);
            break;
        }
        ctx->allow_late_ack = false;
        xmodem_calculate_crc(ctx->data_buffer, ctx->block_size, &ctx->packet.crc);
        ctx->write_cb(1, (uint8_t *)&(ctx->packet.preamble), &ctx->write_success);
        ctx->write_cb(1, (uint8_t *)&(ctx->packet.id), &ctx->write_success);
        ctx->write_cb(1, (uint8_t *)&(ctx->packet.id_complement), &ctx->write_success);
        ctx->write_cb(ctx->block_size, ctx->data_buffer, &ctx->write_success);

        uint8_t crc_high = (ctx->packet.crc) >> 8;
        uint8_t crc_low = (ctx->packet.crc) & (0x00FF);
        ctx->write_cb(1, (uint8_t *)&(crc_high), &ctx->write_success);
        ctx->write_cb(1, (uint8_t *)&(crc_low), &ctx->write_success);

        if (ctx->write_success) {
            ctx->state = XMODEM_TRANSMIT_WAIT_FOR_C_ACK;
            ctx->write_block_timer = current_time;
            printf("xmodem_transmit_process: WRITE_BLOCK packet_id:%d, send:%d bytes\n",
                   ctx->packet.id, ctx->payload_pos);
        }
        break;
    case XMODEM_TRANSMIT_WRITE_BLOCK_TIMEOUT:
        xmodem_abort(ctx);
        break;
    case XMODEM_TRANSMIT_WAIT_FOR_C_ACK:
        if (current_time - ctx->write_block_timer > TRANSFER_ACK_TIMEOUT) {
            ctx->allow_late_ack = true;
            ctx->state = XMODEM_TRANSMIT_WRITE_BLOCK_FAILED;
            break;
        }
        if (!ctx->is_inbound_empty_cb()) {
            ctx->read_cb(1, &ctx->inbound, &returned_size);
            if (!returned_size) {
                break;
            }

            if (ctx->inbound == ACK) {
                xmodem_accept_ack(ctx);
            } else if (ctx->inbound == NACK) {
                ctx->allow_late_ack = false;
                ctx->state = XMODEM_TRANSMIT_WRITE_BLOCK_FAILED;
            } else {
                printf("xmodem_transmit_process: unexpected ACK byte 0x%02X\n", ctx->inbound);
                xmodem_abort(ctx);
            }
        }
        break;
    case XMODEM_TRANSMIT_WRITE_BLOCK_FAILED:
        if (ctx->write_block_retries >= WRITE_BLOCK_MAX_RETRIES) {
            xmodem_abort(ctx);
        } else {
            ctx->write_block_retries++;
            ctx->state = XMODEM_TRANSMIT_WRITE_BLOCK;
            ctx->write_block_timer = current_time;
        }
        break;
    case XMODEM_TRANSMIT_ABOUT_TRANSFER:
        break;
    case XMODEM_TRANSMIT_C_ACK_RECEIVED:
        if (ctx->payload_pos >= ctx->payload_size) {
            ctx->state = XMODEM_TRANSMIT_WRITE_EOT;
        } else {
            ctx->write_block_retries = 0;
            ctx->state = XMODEM_TRANSMIT_WRITE_BLOCK;
            ctx->write_block_timer = current_time;
        }
        break;
    case XMODEM_TRANSMIT_WRITE_EOT:
        ctx->ctrl = EOT;
        ctx->write_cb(1, &ctx->ctrl, &ctx->write_success);
        if (ctx->write_success) {
            ctx->write_block_timer = current_time;
            ctx->state = XMODEM_TRANSMIT_WAIT_FOR_EOT_ACK;
        } else if (ctx->write_eot_retries >= WRITE_EOT_MAX_RETRIES) {
            xmodem_abort(ctx);
        } else {
            ctx->write_eot_retries++;
        }
        break;
    case XMODEM_TRANSMIT_WAIT_FOR_EOT_ACK:
        if (current_time - ctx->write_block_timer > TRANSFER_EOT_TIMEOUT) {
            if (ctx->write_eot_retries >= WRITE_EOT_MAX_RETRIES) {
                xmodem_abort(ctx);
            } else {
                ctx->write_eot_retries++;
                ctx->state = XMODEM_TRANSMIT_WRITE_EOT;
            }
            break;
        }
        if (!ctx->is_inbound_empty_cb()) {
            ctx->read_cb(1, &ctx->inbound, &returned_size);
            if (!returned_size) {
                break;
            }
            if (ctx->inbound == ACK) {
                ctx->state = XMODEM_TRANSMIT_COMPLETE;
            } else if (ctx->inbound == NACK) {
                if (ctx->write_eot_retries >= WRITE_EOT_MAX_RETRIES) {
                    xmodem_abort(ctx);
                } else {
                    ctx->write_eot_retries++;
                    ctx->state = XMODEM_TRANSMIT_WRITE_EOT;
                }
            } else {
                printf("xmodem_transmit_process: unexpected EOT byte 0x%02X\n", ctx->inbound);
                xmodem_abort(ctx);
            }
        }
        break;
    case XMODEM_TRANSMIT_TIMEOUT_EOT:
        xmodem_abort(ctx);
        break;
    case XMODEM_TRANSMIT_WRITE_ETB:
        ctx->ctrl = ETB;
        ctx->write_cb(1, &ctx->ctrl, &ctx->write_success);
        if (ctx->write_success) {
            ctx->state = XMODEM_TRANSMIT_WAIT_FOR_ETB_ACK;
            ctx->write_block_timer = current_time;
        }
        break;
    case XMODEM_TRANSMIT_TIMEOUT_ETB:
        if (ctx->write_block_retries < WRITE_ETB_MAX_RETRIES) {
            ctx->write_etb_retries++;
            ctx->state = XMODEM_TRANSMIT_WRITE_ETB;
        } else {
            ctx->state = XMODEM_TRANSMIT_COMPLETE;
        }
        break;
    case XMODEM_TRANSMIT_COMPLETE:
        break;
    case XMODEM_TRANSMIT_UNKNOWN:
        xmodem_abort(ctx);
        break;
    default:
        xmodem_abort(ctx);
        break;
    }

    return 0;
}
