/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __XMODEM_H__
#define __XMODEM_H__

#include <stdint.h>

typedef enum {
    SOH = 0x01,
    STX = 0x02,
    EOT = 0x04,
    ACK = 0x06,
    NACK = 0x15,
    ETB = 0x17,
    CAN = 0x18,
    CTRL_Z = 0x1A,
    CRC16 = 0x43
} xmodem_control_characters_t;

#define XMODEM_BLOCK_SIZE       1024
#define XMODEM_128_BLOCK_SIZE   128
#define XMODEM_1K_BLOCK_SIZE    1024

typedef struct {
    uint8_t preamble;
    uint8_t id;
    uint8_t id_complement;
    uint16_t crc;
} xmodem_packet_t;

uint8_t xmodem_calculate_crc(const uint8_t *data, const uint32_t size, uint16_t *result);

uint32_t joyinside_calculate_crc32(uint32_t crc, uint8_t const *buf, uint32_t len);

/**
 * @brief 
 * 
 * @param file_path 
 * @param file_size 
 * @return uint32_t 非0表示计算后的crc值, 0表示计算失败
 */
int joyinside_calculate_file_crc32(const char *file_path, uint32_t file_size, uint32_t *out_crc32);

#endif