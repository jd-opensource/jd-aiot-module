/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __JD__GATT_TLS_H__
#define __JD__GATT_TLS_H__

#include <stdint.h>
#include <stddef.h>
#include "host/ble_gap.h"

#ifndef CONFIG_MAX_APP_FRAME_SIZE
#define CONFIG_MAX_APP_FRAME_SIZE (1024)
#endif

#ifndef CONFIG_MAX_CONNECTION_COUNT
#define CONFIG_MAX_CONNECTION_COUNT (1)
#endif

#define KEY_LEN (16)

typedef enum {
    GATT_TLS_ROLE_CLIENT,
    GATT_TLS_ROLE_SERVER,
} gatt_tls_role_t;

typedef enum {
    GATT_TLS_TYPE_PROVISION,
    GATT_TLS_TYPE_LOGIN,
} gatt_tls_type_t;

typedef enum {
    GATT_TLS_OOB_TYPE_NO_OOB,
    GATT_TLS_OOB_TYPE_STATIC_OOB,
    GATT_TLS_OOB_TYPE_INPUT_PUSH,
    GATT_TLS_OOB_TYPE_INPUT_NUMBER,
    GATT_TLS_OOB_TYPE_INPUT_ALPHANUMERICS,
    GATT_TLS_OOB_TYPE_OUTPUT_NUMBER,
    GATT_TLS_OOB_TYPE_OUTPUT_ALPHANUMERICS,
} gatt_tls_oob_type_t;

typedef enum {
    HANDSHAKE_STATUS_SUCCESS,
    HANDSHAKE_STATUS_SERVER_DECRYPT_FAIL,
    HANDSHAKE_STATUS_SERVER_VERIFY_FAIL,
    HANDSHAKE_STATUS_SKIPPED,
    HANDSHAKE_STATUS_RESTART,
    HANDSHAKE_STATUS_CLIENT_DECRYPT_FAIL,
    HANDSHAKE_STATUS_CLIENT_VERIFY_FAIL,
    HANDSHAKE_STATUS_CLIENT_UNEXPECT_MSG,
    HANDSHAKE_STATUS_CLIENT_TYPE_NOT_SUPPORT,
    HANDSHAKE_STATUS_CLIENT_ENCRYPT_FAIL,
    HANDSHAKE_STATUS_CLIENT_SEND_FAIL,
} gatt_handshake_status_t;

typedef int (*jd_service_send_cb_t)(int conn_id, const uint8_t *data, size_t len);
typedef struct {
    gatt_tls_role_t role;
    gatt_tls_type_t type;
    uint16_t mtu;                                                  //equals att_mtu - 3
    jd_service_send_cb_t send_cb;                               //gatt send function
    void (*recv_cb)(int conn_id, uint8_t *data, size_t len); //recv decrypted app data
    void (*channel_established_cb)(int conn_id, uint16_t mtu);
    void (*channel_destroyed_cb)(int conn_id);
    void (*handshake_status_cb)(int conn_id, gatt_handshake_status_t code);
} gatt_tls_ctx_t;

int jd_gatt_tls_init(void);
int jd_gatt_tls_set_base_key(uint8_t key[KEY_LEN]);
int jd_gatt_tls_set_user_salt(uint8_t *user_salt, size_t user_salt_len);

int jd_gatt_tls_set_oob_type(gatt_tls_oob_type_t oob_type);
int jd_gatt_tls_get_current_oob_type(void);
int jd_gatt_tls_deinit(void);
int jd_gatt_tls_set_static_oob(const uint8_t *oob, size_t oob_len);

typedef int (*output_number)(uint32_t num);
typedef int (*output_string)(const char *str);
typedef void (*output_stop)(void);
typedef int (*notify_user_input)(void *cipher_ctx);

int jd_gatt_tls_register_output_number_callback(output_number output_number_cb, output_stop output_stop_cb);
int jd_gatt_tls_register_output_string_callback(output_string output_string_cb, output_stop output_stop_cb);
int jd_gatt_tls_register_input_callback(notify_user_input input_cb);

int jd_gatt_tls_input_string(void *cipher_ctx, const char *str);
int jd_gatt_tls_input_number(void *cipher_ctx, uint32_t num);
int jd_gatt_tls_input_key_push(void *cipher_ctx);

int jd_gatt_tls_connect(int conn_id, const gatt_tls_ctx_t *ctx);

int jd_gatt_tls_disconnect(int conn_id);

int jd_gatt_tls_send(int conn_id, const uint8_t *data, size_t len);

void jd_gatt_tls_recv(int conn_id, const uint8_t *data, size_t len);

#endif
