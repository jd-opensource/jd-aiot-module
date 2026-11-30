/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __JOYINSIDE_FORMAT_H__
#define __JOYINSIDE_FORMAT_H__


typedef enum {
    UART_XIOT_FORMAT_BOOL = 1,
    UART_XIOT_FORMAT_UINT8,
    UART_XIOT_FORMAT_UINT16,
    UART_XIOT_FORMAT_UINT32,
    UART_XIOT_FORMAT_INT8,
    UART_XIOT_FORMAT_INT16,
    UART_XIOT_FORMAT_INT32,
    UART_XIOT_FORMAT_FLOAT,
    UART_XIOT_FORMAT_STRING,
    UART_XIOT_FORMAT_HEX,
    UART_XIOT_FORMAT_NUMBER,
    UART_XIOT_FORMAT_ARRAY,
    UART_XIOT_FORMAT_COMBINATION,
    UART_XIOT_FORMAT_MAX
} format_t;

/**
 * @brief uart protocol general error code
 * 
 */
#define UART_PROTOCOL_SUCCESS               (0)
#define UART_PROTOCOL_WAIT_EXECUTE          (1)

#define UART_PROTOCOL_ERR_UNDEFINED         (-1)
#define UART_PROTOCOL_ERR_INTERNAL          (-2)
#define UART_PROTOCOL_ERR_INVALID_ACCESSKEY (-3)
#define UART_PROTOCOL_ERR_DEVICE_NOT_FOUND  (-4)
#define UART_PROTOCOL_ERR_UNSUPPORTED_REQ   (-5)
#define UART_PROTOCOL_ERR_TIMEOUT           (-6)

#define UART_SPEC_RESULT_CODE_SUCCESS       (0x0)
#define UART_SPEC_RESULT_CODE_FAILED        (0x1)
#define UART_SPEC_RESULT_CODE_UNKNOWN_ERR   (0xFF)

#endif