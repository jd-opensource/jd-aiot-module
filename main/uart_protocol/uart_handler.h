/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __UART_PROTOCOL_H__
#define __UART_PROTOCOL_H__

#include <stdint.h>
#include <stdbool.h>
#include "protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 帧开销：头8字节(magic2 + version2 + action2 + len2) + 校验1字节 */
#define PROTOCOL_FRAME_OVERHEAD                 (9)
#define PROTOCOL_MAX_SIZE                       (1024)
#define PROTOCOL_PAYLOAD_MAX_SIZE               (PROTOCOL_MAX_SIZE - PROTOCOL_FRAME_OVERHEAD)

typedef enum {
    ERROR_NONE = 0,
    ERROR_INVALID_FRAME,
    ERROR_INVALID_ACTION,
    ERROR_INVALID_DATA,
    ERROR_CHECKSUM,
    ERROR_SYSTEM
} error_code_t;

typedef enum {
    UART_PROTOCOL_MODE_AT = 0,
    UART_PROTOCOL_MODE_XMODEM,
    UART_PROTOCOL_MODE_XMODEM_NET,  /* 网络xmodem: 由独立线程驱动传输 */
} uart_protocol_mode_t;

typedef void (*uart_rsp_cb_t)(uint8_t *payload, uint16_t payload_len, void *user_data);
typedef struct {
    uint16_t action_id;
    uint16_t rsp_action_id;
    uint8_t payload[PROTOCOL_MAX_SIZE];
    uint16_t payload_len;
    uint32_t timeout_ms;
    uart_rsp_cb_t rsp_cb;
    void *user_data;
} uart_cmd_t;




void uart_init(void);

void uart_handler(void);

bool uart_transceiver_send(uart_cmd_t *cmd);

bool uart_protocol_raw_send(uint16_t action_id, uint8_t *payload, uint16_t payload_len);
bool uart_protocol_raw_limit_send(uint16_t action_id, uint8_t *payload, uint16_t payload_len, int wait_limit);
bool uart_protocol_send(uint16_t action_id, uint16_t rsp_action_id, uint8_t *payload, uint16_t payload_len, uint32_t timeout_ms, uart_rsp_cb_t rsp_cb, void *user_data);
bool uart_protocol_xmodem_send(uint16_t action_id, uint8_t *payload, uint16_t payload_len);
/**
 * @brief 启动xmodem
 * 
 * @param fireware_path /voice中存储的MCU OTA固件文件名
 * @param fireware_size MCU OTA固件文件大小
 * @return int 
 */
int uart_enter_xmodem_mode(char *fireware_path, size_t fireware_size);
void uart_exit_xmodem_mode(void);
void uart_exit_xmodem_net_mode(void);
int uart_enter_xmodem_1k_mode(char *url, char *md5);

#ifdef __cplusplus
}
#endif

#endif