/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef _GATT_UPPER_TLS_H
#define _GATT_UPPER_TLS_H

#include <stdint.h>
#include <stddef.h>

#define UPPER_MSG_TYPE_LEN (1)
#define CRYPTO_SEQ_LEN (4)
#define CRYPTO_MIC_LEN (4)
#define TRANS_HEAD_LEN (4)
#define TRANS_CRC_LEN (2)
#define ENCYRPTED_UPPER_HEAD_LEN (UPPER_MSG_TYPE_LEN + CRYPTO_SEQ_LEN)
#define UNENCYRPTED_UPPER_HEAD_LEN (UPPER_MSG_TYPE_LEN)
#define ENCYRPTED_UPPER_ADDITION_LEN (ENCYRPTED_UPPER_HEAD_LEN + CRYPTO_MIC_LEN)
#define LOWER_ADDITION_LEN (TRANS_HEAD_LEN + TRANS_CRC_LEN)
#define GATT_TLS_ADDITION_LEN (ENCYRPTED_UPPER_ADDITION_LEN + LOWER_ADDITION_LEN)

#define KEY_LEN (16)
#define IV_LEN (13)
#define ADD_LEN (4)
#define MIC_LEN (4)
#define PUBKEY_LEN (64)
#define SHARED_KEY_LEN (32)

typedef struct {
    uint8_t key[KEY_LEN];
    uint8_t local_base_iv[IV_LEN];
    uint8_t peer_base_iv[IV_LEN];
    uint32_t send_seq;
} gatt_tls_cipher_t;

/**
 * \brief           This function encrypts lingdong protocol app data.
 *
 * \param conn_id   gatt connection id.
 * \param in        The buffer holding the input data.
 * \param len       The length of the input data in Bytes.
 * \param out       The buffer holding the output data.
 *                  The caller should malloc a continuous memory to hold additional head and tail, as below
 *                  lower head + crypto seq + decrypt data + mic + crc, and \p out point to the beginning of "crypto seq"
 *
 * \return          \c 0 on success.
 * \return          error code on failure.
 */
int upper_tls_encrypt(gatt_tls_cipher_t *cipher, const uint8_t *in, size_t len, uint8_t *out);

/**
 * \brief           This function decrypts data from lower transport layer and outs lingdong protocol app data.
 *
 * \param conn_id   gatt connection id.
 * \param in        The buffer comes from lower transport layer.
 * \param len       The length of the input data in Bytes, includes seq len + decrypted data len + mic len.
 * \param out       The buffer holding the app data.
 *                  out buffer len should equals len - ENCYRPTED_UPPER_ADDITION_LEN.
 *
 * \return          \c 0 on success.
 * \return          error code on failure.
 */
int upper_tls_decrypt(gatt_tls_cipher_t *cipher, const uint8_t *in, size_t len, uint8_t *out);

void upper_trans_recv(int conn_id, const uint8_t *data, size_t len);

#endif
