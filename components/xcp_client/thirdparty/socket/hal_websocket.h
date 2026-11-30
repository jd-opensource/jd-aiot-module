/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __HAL_WEBSOCKET_H__
#define __HAL_WEBSOCKET_H__

#include "hal_tls.h"

void *hal_ws_connect(const char *url, int opt_port, const tls_param_t *tls_param, uint32_t timeout_ms);
void hal_ws_disconnect(void *ctx);
int hal_ws_write(void *ctx, const uint8_t *buf, int len, uint32_t timeout_ms);
int hal_ws_write_text(void *ctx, const uint8_t *buf, int len, uint32_t timeout_ms);
int hal_ws_read(void *ctx, uint8_t *buf, int len, uint32_t timeout_ms);

int hal_ws_send_close_frame(void *ctx, uint32_t timeout_ms);
int hal_ws_send_ping_frame(void *ctx, uint32_t timeout_ms);

#endif
