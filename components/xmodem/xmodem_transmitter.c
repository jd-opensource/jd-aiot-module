/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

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
#define WRITE_ETB_MAX_RETRIES           5


typedef struct {
    xmodem_transmit_status_t state;

    /* 传输相关 */
    uint32_t payload_size;
    uint32_t payload_pos;
    uint8_t packet_id;

    /* 当前包 */
    xmodem_packet_t packet;
    uint8_t data_buffer[XMODEM_BLOCK_SIZE];
    uint32_t xmodem_block_size;

    /* 控制 */
    uint8_t inbound;
    uint8_t ctrl;
    uint8_t write_success;
    bool    is_retransmit;

    uint32_t write_block_timer;
    uint8_t write_block_retries;
    uint8_t write_etb_retries;


    /* 回调函数 */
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

xmodem_handle_t xmodem_transmit_create(xmodem_type_t type, uint32_t size)
{
    if (size == 0) {
        return NULL;
    }

    xmodem_ctx_t *ctx = calloc(1, sizeof(xmodem_ctx_t));
    if (!ctx) {
        return NULL;
    }

    if (type == XMODEM_TYPE_128) {
        ctx->xmodem_block_size = XMODEM_128_BLOCK_SIZE;
    } else if (type == XMODEM_TYPE_1K) {
        ctx->xmodem_block_size = XMODEM_1K_BLOCK_SIZE;
    }

    ctx->payload_size = size;
    ctx->packet_id = 1;
    ctx->state = XMODEM_TRANSMIT_INITIAL;

    return (xmodem_handle_t)ctx;
}

void xmodem_transmit_destory(xmodem_handle_t handle)
{
    if (!handle) {
        printf("xmodem_transmit_destory: invalid handle");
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

int xmodem_transmit_process(xmodem_handle_t handle, uint32_t current_time)
{
    xmodem_ctx_t *ctx = (xmodem_ctx_t *)handle;
    uint32_t returned_size = 0;

    if (!ctx) {
        printf("xmodem_transmit_process: invalid handle");
        return -1;
    }
    switch (ctx->state) {
    case XMODEM_TRANSMIT_INITIAL:
        ctx->packet_id = 1;
        ctx->payload_pos = 0;
        ctx->write_block_retries = 0;
        ctx->write_etb_retries = 0;
        ctx->write_block_timer = current_time;
        ctx->state = XMODEM_TRANSMIT_WAIT_FOR_C;
        break;
    case XMODEM_TRANSMIT_WAIT_FOR_C:
        if (current_time - ctx->write_block_timer >= WRITE_BLOCK_TIMEOUT) {
            ctx->state = XMODEM_TRANSMIT_WRITE_BLOCK_TIMEOUT;
            break;
        }
        if (!ctx->is_inbound_empty_cb()) {
            ctx->read_cb(1, &ctx->inbound, &returned_size);
            if (returned_size && ctx->inbound == CRC16) {
                printf("xmodem_transmit_process: CRC16\n");
                ctx->state = XMODEM_TRANSMIT_WRITE_BLOCK;
                ctx->write_block_timer = current_time;
            }
        }
        break;
    case XMODEM_TRANSMIT_WRITE_BLOCK:
        if (current_time - ctx->write_block_timer > WRITE_BLOCK_TIMEOUT) {
            ctx->state = XMODEM_TRANSMIT_WRITE_BLOCK_TIMEOUT;
            break;
        }
        if (ctx->xmodem_block_size == XMODEM_1K_BLOCK_SIZE) {
            ctx->packet.preamble = STX;
        } else {
            ctx->packet.preamble = SOH;
        }        
        ctx->packet.id = ctx->packet_id;
        ctx->packet.id_complement = 0xFF - ctx->packet_id;

        if (!ctx->is_retransmit) {
            int ret = ctx->get_block_cb(ctx->payload_pos, ctx->data_buffer, ctx->xmodem_block_size);
            if (ret < 0) {
                ctx->state = XMODEM_TRANSMIT_WRITE_BLOCK_TIMEOUT;
                ctx->write_block_timer = current_time;
                break;
            }
        }
        ctx->is_retransmit = false;
        xmodem_calculate_crc(ctx->data_buffer, ctx->xmodem_block_size, &ctx->packet.crc);
        ctx->write_cb(1, (uint8_t *)&(ctx->packet.preamble), &ctx->write_success);
        ctx->write_cb(1, (uint8_t *)&(ctx->packet.id), &ctx->write_success);
        ctx->write_cb(1, (uint8_t *)&(ctx->packet.id_complement), &ctx->write_success);
        ctx->write_cb(ctx->xmodem_block_size, ctx->data_buffer, &ctx->write_success);

        uint8_t crc_high = (ctx->packet.crc) >> 8;
        uint8_t crc_low = (ctx->packet.crc) & (0x00FF);
        ctx->write_cb(1, (uint8_t *)&(crc_high), &ctx->write_success);
        ctx->write_cb(1, (uint8_t *)&(crc_low), &ctx->write_success);

        if (ctx->write_success) {
            ctx->state = XMODEM_TRANSMIT_WAIT_FOR_C_ACK;
            ctx->write_block_timer = current_time;
        }
        printf("xmodem_transmit_process: WRITE_BLOCK success packet_id:%d, send:%d bytes\n", ctx->packet.id, ctx->payload_pos);
        break;
    case XMODEM_TRANSMIT_WRITE_BLOCK_TIMEOUT:
        ctx->state = XMODEM_TRANSMIT_WRITE_BLOCK_FAILED;
        break;
    case XMODEM_TRANSMIT_WAIT_FOR_C_ACK:
        if (current_time - ctx->write_block_timer > TRANSFER_ACK_TIMEOUT) {
            printf("xmodem: ACK timeout for packet_id:%d\n", ctx->packet_id);
            ctx->state = XMODEM_TRANSMIT_WRITE_BLOCK_FAILED;
            break;
        }
        if (!ctx->is_inbound_empty_cb()) {
            ctx->read_cb(1, &ctx->inbound, &returned_size);
            if (!returned_size) {
                break;
            }

            // printf("xmodem: recv byte=0x%02X while waiting ACK for packet_id:%d\n", ctx->inbound, ctx->packet_id);

            if (ctx->inbound == ACK) {
                if (ctx->packet_id == 0xFF) {
                    ctx->packet_id = 0x01;
                } else {
                    ctx->packet_id++;
                }
                ctx->payload_pos += ctx->xmodem_block_size;
                ctx->state = XMODEM_TRANSMIT_C_ACK_RECEIVED;
                if (ctx->payload_pos >= ctx->payload_size) {
                    ctx->state = XMODEM_TRANSMIT_WRITE_EOT;
                } else {
                    ctx->write_block_retries = 0;
                    ctx->state = XMODEM_TRANSMIT_WRITE_BLOCK;
                }
            } else if (ctx->inbound == NACK) {
                printf("xmodem: NACK received for packet_id:%d, will retransmit\n", ctx->packet_id);
                ctx->state = XMODEM_TRANSMIT_WRITE_BLOCK_FAILED;
            } else {
                printf("xmodem: unexpected byte=0x%02X ignored, waiting ACK for packet_id:%d\n", ctx->inbound, ctx->packet_id);
            }
        }
        break;
    case XMODEM_TRANSMIT_WRITE_BLOCK_FAILED:
        if (ctx->write_block_retries > WRITE_BLOCK_MAX_RETRIES) {
            ctx->state = XMODEM_TRANSMIT_ABOUT_TRANSFER;
        } else {
            ctx->write_block_retries++;
            ctx->is_retransmit = true;
            ctx->state = XMODEM_TRANSMIT_WRITE_BLOCK;
            ctx->write_block_timer = current_time;
        }
        break;
    case XMODEM_TRANSMIT_ABOUT_TRANSFER:
        ctx->ctrl = CAN;
        ctx->write_cb(1, &ctx->ctrl, &ctx->write_success);
        break;
    case XMODEM_TRANSMIT_C_ACK_RECEIVED:
        if (ctx->payload_pos >= ctx->payload_size) {
            ctx->state = XMODEM_TRANSMIT_WRITE_EOT;
        } else {
            ctx->write_block_retries = 0;
            ctx->state = XMODEM_TRANSMIT_WRITE_BLOCK;
        }
        break;
    case XMODEM_TRANSMIT_WRITE_EOT:
        ctx->ctrl = EOT;
        ctx->write_cb(1, &ctx->ctrl, &ctx->write_success);
        if (ctx->write_success) {
            ctx->write_block_timer = current_time;
            ctx->state = XMODEM_TRANSMIT_WAIT_FOR_EOT_ACK;
        }
        break;
    case XMODEM_TRANSMIT_WAIT_FOR_EOT_ACK:
        if (current_time - ctx->write_block_timer > TRANSFER_EOT_TIMEOUT) {
            ctx->state = XMODEM_TRANSMIT_ABOUT_TRANSFER;
            break;
        }
        if (!ctx->is_inbound_empty_cb()) {
            ctx->read_cb(1, &ctx->inbound, &returned_size);
            if (returned_size && ctx->inbound == ACK) {
                ctx->state = XMODEM_TRANSMIT_COMPLETE;
            }
        }
        break;
    case XMODEM_TRANSMIT_TIMEOUT_EOT:
        ctx->state = XMODEM_TRANSMIT_ABOUT_TRANSFER;    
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
        ctx->state = XMODEM_TRANSMIT_ABOUT_TRANSFER;
        break;
    default:
        ctx->state = XMODEM_TRANSMIT_UNKNOWN;
        break;
    }

    return 0;
}
