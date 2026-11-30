/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef BLE_GATT_TLS_H
#define BLE_GATT_TLS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// configure status 应答格式 (0x26):
// | cmd(0x26) | msgID | status(2 bytes) |
// status 定义:
// 0x0000: 配网成功
// 0x0001: 正在连接Wifi
// 0x8001: 连接WIFI失败
// 0x0002: 正在获取证书
// 0x8002: 获取证书失败
// 0x0003: 正在连接服务器
// 0x8003: 服务器连接失败
// 0xFFFE: 未知错误
// 0xFFFF: 未收到配置消息

typedef enum {
    WIFI_STATUS_BLE_PAIR_SUCCESS = 0x0000,
    WIFI_STATUS_WIFI_CONNECTING = 0x0001,
    WIFI_STATUS_WIFI_CONNECTION_FAILED = 0x8001,
    WIFI_STATUS_CERT_REQUEST = 0x0002,
    WIFI_STATUS_CERT_REQUEST_FAILED = 0x8002,
    WIFI_STATUS_XIOT_CONECTING = 0x0003,
    WIFI_STATUS_XIOT_CONNECTION_FAILED = 0x8003,
    WIFI_STATUS_UNKNOWN = 0xFFFE,
    WIFI_STATUS_NOT_RECEIVED_CONFIG = 0xFFFF
} wifi_status_t;

/**
 * 初始化GATT TLS服务
 * @return 0表示成功，其他值表示错误
 */
int gatt_tls_srv_init(void);

/**
 * 重置GATT TLS连接句柄
 * 在连接断开时调用此函数来重置内部连接状态
 */
void ble_gatt_tls_reset_connection(void);


void start_advertise(void);

int nimble_server_gap_event(struct ble_gap_event *event, void *arg);

void ble_server_disconnect_safe(void);

#ifdef __cplusplus
}
#endif

#endif /* BLE_GATT_TLS_H */