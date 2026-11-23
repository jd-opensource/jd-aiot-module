/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

#include "xmodem.h"

uint8_t xmodem_calculate_crc(const uint8_t *data, const uint32_t size, uint16_t *result)
{
    uint16_t crc = 0;
    uint32_t count = size;
    uint8_t status = false;
    uint8_t i = 0;

    if (data != 0 && result != 0) {
        status = true;

        while (count-- > 0) {
            crc = crc ^ (uint16_t) *data << 8;
            data++;
            i = 8;

            do {
                if (0x8000 & crc) {
                    crc = crc << 1 ^ 0x1021;
                } else {
                    crc = crc << 1;
                }
            } while (--i > 0);
        }

        *result = crc;
    }
    return status;
}

uint32_t joyinside_calculate_crc32(uint32_t crc, uint8_t const *buf, uint32_t len)
{
    while (len--) {
        crc ^= *buf++;
        for (int i = 0; i < 8; i++) {
            if (crc & 1)
                crc = (crc >> 1) ^ 0xEDB88320;
            else
                crc >>= 1;
        }
    }
    return crc;
}

#define CRC32_READ_BUF_SIZE 1024
int joyinside_calculate_file_crc32(const char *file_path, uint32_t file_size, uint32_t *out_crc32)
{
    int fd;
    uint8_t buf[CRC32_READ_BUF_SIZE];
    ssize_t read_len;
    uint32_t crc = 0xFFFFFFFF;
    uint32_t total_read = 0;

    if (!file_path || file_size == 0) {
        printf("invalid param");
        return -1;
    }

    fd = open(file_path, O_RDONLY);
    if (fd < 0) {
        printf("open file(%s) failed, errno=%d(%s)",
                          file_path, errno, strerror(errno));
        return -1;
    }

    while (total_read < file_size) {
        uint32_t need_read = file_size - total_read;
        if (need_read > CRC32_READ_BUF_SIZE) {
            need_read = CRC32_READ_BUF_SIZE;
        }

        read_len = read(fd, buf, need_read);
        if (read_len < 0) {
            printf("read file failed, errno=%d(%s)",
                              errno, strerror(errno));
            close(fd);
            return -1;
        }

        if (read_len == 0) {
            // EOF
            break;
        }

        crc = joyinside_calculate_crc32(crc, buf, read_len);
        total_read += read_len;
    }

    close(fd);

    if (total_read != file_size) {
        printf("file size mismatch, read=%d expect=%d",
                          total_read, file_size);
        return -1;
    }
    *out_crc32 = crc ^ 0xFFFFFFFF;

    return 0;
}