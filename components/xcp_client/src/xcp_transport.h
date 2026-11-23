/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __XCP_TRANSPORT_H__
#define __XCP_TRANSPORT_H__

#include <stdint.h>

typedef struct {
    const char *ServerLTPK;    // 服务端公钥
    const char *DeviceLTPK;    // 设备公钥
    const char *DeviceLTSK;    // 设备私钥
    const char *did;
    const char *dev_type;
    const char *dev_cert;
    const char *dev_prvi_key;
} dev_info_t;

void *xcp_new(const dev_info_t *dev_info);
void xcp_free(void *ctx);

int xcp_connect(void *ctx, const char *url, int opt_port, uint32_t timeout_ms);
void xcp_disconnect(void *ctx);
int xcp_write(void *ctx, const unsigned char *buf, int len, uint32_t timeout_ms);
int xcp_read(void *ctx, unsigned char *buf, int len, uint32_t timeout_ms);

#endif
