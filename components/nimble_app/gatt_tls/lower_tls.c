/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include "upper_tls.h"
#include "lower_tls.h"

#include "joyinside_log.h"

#ifndef container_of
#define container_of(ptr, type, member) ({                      \
        const typeof( ((type *)0)->member ) *__mptr = (ptr);    \
        (type *)( (char *)__mptr - offsetof(type,member) ); })
#endif

#define MAX_TRANS_RX_FRAME_SIZE (CONFIG_MAX_APP_FRAME_SIZE + GATT_TLS_ADDITION_LEN)

typedef enum {
    PDU_RX_STATE_WAIT_NEW_FRAME,
    PDU_RX_STATE_WAIT_LEFT_FRAME_DATA,
} rx_state_t;

typedef struct {
    rx_state_t state;
    uint8_t *buf;
    int write_offset;
    int frame_len;
} rx_ctx_t;

typedef struct {
    jd_service_send_cb_t send_cb;
} tx_ctx_t;

typedef struct {
    bool used;
    int conn_id;
    int mtu;
    tx_ctx_t tx;
    rx_ctx_t rx;
} lower_tls_channel_t;

static lower_tls_channel_t g_trans_channels[CONFIG_MAX_CONNECTION_COUNT];

static uint16_t const crc16_table[256] = {
    0x0000, 0xC0C1, 0xC181, 0x0140, 0xC301, 0x03C0, 0x0280, 0xC241,
    0xC601, 0x06C0, 0x0780, 0xC741, 0x0500, 0xC5C1, 0xC481, 0x0440,
    0xCC01, 0x0CC0, 0x0D80, 0xCD41, 0x0F00, 0xCFC1, 0xCE81, 0x0E40,
    0x0A00, 0xCAC1, 0xCB81, 0x0B40, 0xC901, 0x09C0, 0x0880, 0xC841,
    0xD801, 0x18C0, 0x1980, 0xD941, 0x1B00, 0xDBC1, 0xDA81, 0x1A40,
    0x1E00, 0xDEC1, 0xDF81, 0x1F40, 0xDD01, 0x1DC0, 0x1C80, 0xDC41,
    0x1400, 0xD4C1, 0xD581, 0x1540, 0xD701, 0x17C0, 0x1680, 0xD641,
    0xD201, 0x12C0, 0x1380, 0xD341, 0x1100, 0xD1C1, 0xD081, 0x1040,
    0xF001, 0x30C0, 0x3180, 0xF141, 0x3300, 0xF3C1, 0xF281, 0x3240,
    0x3600, 0xF6C1, 0xF781, 0x3740, 0xF501, 0x35C0, 0x3480, 0xF441,
    0x3C00, 0xFCC1, 0xFD81, 0x3D40, 0xFF01, 0x3FC0, 0x3E80, 0xFE41,
    0xFA01, 0x3AC0, 0x3B80, 0xFB41, 0x3900, 0xF9C1, 0xF881, 0x3840,
    0x2800, 0xE8C1, 0xE981, 0x2940, 0xEB01, 0x2BC0, 0x2A80, 0xEA41,
    0xEE01, 0x2EC0, 0x2F80, 0xEF41, 0x2D00, 0xEDC1, 0xEC81, 0x2C40,
    0xE401, 0x24C0, 0x2580, 0xE541, 0x2700, 0xE7C1, 0xE681, 0x2640,
    0x2200, 0xE2C1, 0xE381, 0x2340, 0xE101, 0x21C0, 0x2080, 0xE041,
    0xA001, 0x60C0, 0x6180, 0xA141, 0x6300, 0xA3C1, 0xA281, 0x6240,
    0x6600, 0xA6C1, 0xA781, 0x6740, 0xA501, 0x65C0, 0x6480, 0xA441,
    0x6C00, 0xACC1, 0xAD81, 0x6D40, 0xAF01, 0x6FC0, 0x6E80, 0xAE41,
    0xAA01, 0x6AC0, 0x6B80, 0xAB41, 0x6900, 0xA9C1, 0xA881, 0x6840,
    0x7800, 0xB8C1, 0xB981, 0x7940, 0xBB01, 0x7BC0, 0x7A80, 0xBA41,
    0xBE01, 0x7EC0, 0x7F80, 0xBF41, 0x7D00, 0xBDC1, 0xBC81, 0x7C40,
    0xB401, 0x74C0, 0x7580, 0xB541, 0x7700, 0xB7C1, 0xB681, 0x7640,
    0x7200, 0xB2C1, 0xB381, 0x7340, 0xB101, 0x71C0, 0x7080, 0xB041,
    0x5000, 0x90C1, 0x9181, 0x5140, 0x9301, 0x53C0, 0x5280, 0x9241,
    0x9601, 0x56C0, 0x5780, 0x9741, 0x5500, 0x95C1, 0x9481, 0x5440,
    0x9C01, 0x5CC0, 0x5D80, 0x9D41, 0x5F00, 0x9FC1, 0x9E81, 0x5E40,
    0x5A00, 0x9AC1, 0x9B81, 0x5B40, 0x9901, 0x59C0, 0x5880, 0x9841,
    0x8801, 0x48C0, 0x4980, 0x8941, 0x4B00, 0x8BC1, 0x8A81, 0x4A40,
    0x4E00, 0x8EC1, 0x8F81, 0x4F40, 0x8D01, 0x4DC0, 0x4C80, 0x8C41,
    0x4400, 0x84C1, 0x8581, 0x4540, 0x8701, 0x47C0, 0x4680, 0x8641,
    0x8201, 0x42C0, 0x4380, 0x8341, 0x4100, 0x81C1, 0x8081, 0x4040
};

static inline uint16_t crc16_byte(uint16_t crc, const uint8_t data)
{
    return (crc >> 8) ^ crc16_table[(crc ^ data) & 0xff];
}

static uint16_t inline crc16_recursive(uint16_t crc, uint8_t const *data, size_t len)
{
    while (len--)
        crc = crc16_byte(crc, *data++);
    return crc;
}

static uint16_t inline crc16(const uint8_t *data, size_t len)
{
    return crc16_recursive(0, data, len);
}

uint16_t jd_crc16(const uint8_t *data, size_t len)
{
    return crc16_recursive(0, data, len);
}

static lower_tls_channel_t *find_trans_channel(int conn_id)
{
    for (int i = 0; i < CONFIG_MAX_CONNECTION_COUNT; i++) {
        if (g_trans_channels[i].used && g_trans_channels[i].conn_id == conn_id) {
            return &g_trans_channels[i];
        }
    }
    return NULL;
}

static inline void rx_clear(rx_ctx_t *rx)
{
    rx->state = PDU_RX_STATE_WAIT_NEW_FRAME;
    rx->write_offset = 0;
    rx->frame_len = 0;
}

static void completed_frame_recv(rx_ctx_t *rx)
{
    // joyinside_log_info("");

    // uint32_t left = rx->frame_len;
    // uint32_t print_offset = 0;
    // int i = 0;
    // while (left > 0) {
    //     if (left > 40) {
    //         joyinside_log_err("seg%d %s", i++, bt_hex(rx->buf+print_offset, 40));
    //         print_offset += 40;
    //         left -= 40;
    //     } else {
    //         joyinside_log_err("seg%d %s", i++, bt_hex(rx->buf+print_offset, left));
    //         print_offset += left;
    //         left = 0;
    //     }
    // }

    lower_tls_channel_t *channel = NULL;
    int crc_offset = rx->frame_len - 2;
    uint16_t expect_crc = (rx->buf[crc_offset] << 8) | rx->buf[crc_offset + 1];
    uint8_t *payload = rx->buf + TRANS_HEAD_LEN;
    size_t payload_len = rx->frame_len - LOWER_ADDITION_LEN;

    joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, rx->buf, rx->frame_len);

    uint16_t cal_crc = crc16(payload, payload_len);
    if (cal_crc != expect_crc) {
        joyinside_log_err("crc check failed, expect: %04x, cal_crc: %04x", expect_crc, cal_crc);
        goto exit;
    }

    channel = container_of(rx, lower_tls_channel_t, rx);
    upper_trans_recv(channel->conn_id, payload, payload_len);

exit:
    rx_clear(rx);
}

static void rx_frame_data_recv(rx_ctx_t *rx, const uint8_t *data, int len)
{
    if (len + rx->write_offset <= rx->frame_len) {
        memcpy(rx->buf + rx->write_offset, data, len);
        rx->write_offset += len;
        if (rx->write_offset == rx->frame_len) {
            completed_frame_recv(rx);
        }
    } else {
        joyinside_log_warn("invalid frame len, drop it!");
        rx_clear(rx);
    }
}

static void rx_new_frame_recv(rx_ctx_t *rx, const uint8_t *data, int len)
{
    uint16_t upper_len = (data[2] << 8) | data[3];
    if (data[0] != 'T' ||
        data[1] != 'S' ||
        upper_len > (MAX_TRANS_RX_FRAME_SIZE - LOWER_ADDITION_LEN) ||
        upper_len == 0) {
        joyinside_log_warn("invalid frame head!");
        return;
    }

    rx->frame_len = upper_len + LOWER_ADDITION_LEN;
    memcpy(rx->buf, data, len);

    //joyinside_log_warn("rx_new_frame_recv %d,%d",upper_len,len);
    if (upper_len == len - LOWER_ADDITION_LEN) {
        completed_frame_recv(rx);
    } else {
        rx->state = PDU_RX_STATE_WAIT_LEFT_FRAME_DATA;
        rx->write_offset = len;    
    }
}

static void rx_data_recv(rx_ctx_t *rx, const uint8_t *data, int len)
{
    if (rx->state == PDU_RX_STATE_WAIT_NEW_FRAME) {
        rx_new_frame_recv(rx, data, len);
    } else if (rx->state == PDU_RX_STATE_WAIT_LEFT_FRAME_DATA) {
        rx_frame_data_recv(rx, data, len);
    }
}

int lower_trans_open(int conn_id, int mtu, jd_service_send_cb_t send_cb)
{
    lower_tls_channel_t *channel = NULL;
    for (int i = 0; i < CONFIG_MAX_CONNECTION_COUNT; i++) {
        if (!g_trans_channels[i].used) {
            channel = &g_trans_channels[i];
            break;
        }
    }

    if (!channel) {
        joyinside_log_err("can not find avaliable channel");
        return -1;
    }

    channel->rx.buf = heap_caps_malloc(MAX_TRANS_RX_FRAME_SIZE, MALLOC_CAP_SPIRAM);
    if (!channel->rx.buf) {
        joyinside_log_err("OOM at %s:%d", __func__, __LINE__);
        return -1;
    }
    joyinside_log_info("lower_trans_open: allocated %d bytes for conn_id=%d", MAX_TRANS_RX_FRAME_SIZE, conn_id);

    rx_clear(&channel->rx);
    channel->conn_id = conn_id;
    channel->mtu = mtu;
    channel->tx.send_cb = send_cb;
    channel->used = true;
    joyinside_log_info("channel->used=%d",channel->used);
    return 0;
}

int lower_trans_close(int conn_id)
{
    joyinside_log_info("lower_trans_close, conn_id=%d", conn_id);
    lower_tls_channel_t *channel = find_trans_channel(conn_id);
    if (channel) {
        channel->used = false;
        joyinside_log_info("lower_trans_close: freeing rx.buf=%p for conn_id=%d", channel->rx.buf, conn_id);
        free(channel->rx.buf);
        channel->rx.buf = NULL;
        joyinside_log_info("lower_trans_close: rx.buf freed for conn_id=%d", conn_id);
    }

    return 0;
}

static inline void fill_trans_head_tail(uint8_t *payload, size_t len)
{
    uint8_t *head = payload - TRANS_HEAD_LEN;
    uint8_t *tail = payload + len;
    uint16_t crc = crc16(payload, len);
    head[0] = 'T';
    head[1] = 'S';
    head[2] = (len >> 8) & 0xff;
    head[3] = len & 0xff;
    tail[0] = (crc >> 8) & 0xff;
    tail[1] = crc & 0xff;
}

int lower_trans_send(int conn_id, uint8_t *data, size_t len)
{
    int rc = 0;
    lower_tls_channel_t *channel = find_trans_channel(conn_id);
    if (!channel) {
        joyinside_log_err("can not find lower transport channel, conn_id(%d)", conn_id);
        return -1;
    }

    fill_trans_head_tail(data, len);

    uint8_t *payload = data - TRANS_HEAD_LEN;
    size_t size = len + TRANS_HEAD_LEN + TRANS_CRC_LEN;

    joyinside_log_info("data(%d):", size);
    joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, payload, size);

    while (size) {
        size_t slice_len = (size > channel->mtu) ? channel->mtu : size;
        rc = channel->tx.send_cb(conn_id, payload, slice_len);
        if (rc) {
            joyinside_log_err("send_cb failed, rc = %d", rc);
            break;
        }
        payload += slice_len;
        size -= slice_len;
    }

    return rc;
}

int lower_trans_recv(int conn_id, const uint8_t *data, size_t len)
{
    lower_tls_channel_t *channel = find_trans_channel(conn_id);
    if (!channel) {
        joyinside_log_err("can not find lower transport channel, conn_id(%d)", conn_id);
        return -1;
    }

    rx_data_recv(&channel->rx, data, len);
    return 0;
}
