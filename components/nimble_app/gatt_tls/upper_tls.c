/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "jd_gatt_tls.h"
#include "upper_tls.h"
#include "lower_tls.h"
#include "mbedtls/ccm.h"
#include "os/endian.h"
#include "joyinside_log.h"

int mbedtls_ccm_decrypt(const uint8_t key[16], uint8_t nonce[13], const uint8_t *enc_msg,
		   size_t msg_len, const uint8_t *aad, size_t aad_len,
		   uint8_t *out_msg, size_t mic_size)
{
    mbedtls_ccm_context ctx;
    int ret;
    mbedtls_ccm_init( &ctx );
    if( mbedtls_ccm_setkey( &ctx, MBEDTLS_CIPHER_ID_AES, key,
                            128 ) != 0 )
    {
        mbedtls_ccm_free( &ctx );
        return -2;
    }
    
    ret = mbedtls_ccm_auth_decrypt( &ctx, msg_len,
                                    nonce, 13,
                                    aad, aad_len,
                                    enc_msg, out_msg,
                                    enc_msg+msg_len,
                                    mic_size);
    mbedtls_ccm_free( &ctx );
    return ret;
}

int mbedtls_ccm_encrypt(const uint8_t key[16], uint8_t nonce[13], const uint8_t *msg,
		   size_t msg_len, const uint8_t *aad, size_t aad_len,
		   uint8_t *out_msg, size_t mic_size)
{
    mbedtls_ccm_context ctx;
    
    int ret;
    mbedtls_ccm_init( &ctx );
    if( mbedtls_ccm_setkey( &ctx, MBEDTLS_CIPHER_ID_AES, key,
                            128 ) != 0 )
    {
        mbedtls_ccm_free( &ctx );
        joyinside_log_err("mbedtls_ccm_setkey fail");
        return -1;
    }

    ret = mbedtls_ccm_encrypt_and_tag( &ctx, msg_len,
                                           nonce, 13,
                                           aad, aad_len,
                                           msg, out_msg,
                                           out_msg + msg_len,
                                           mic_size);
    mbedtls_ccm_free( &ctx );
    
    return ret;
}

/**
 * \brief           This function encrypts lingdong protocol app data.
 *
 * \param conn_id   gatt connection id.
 * \param in        The buffer holding the input data.
 * \param len       The length of the input data in Bytes.
 * \param out       The buffer holding the output data.
 *                  The caller should malloc a continuous memory to hold additional head and tail, as below
 *                  lower head + crypto seq + out + mic + crc, and \p out point to the beginning of "crypto seq"
 *
 * \return          \c 0 on success.
 * \return          error code on failure.
 */
int upper_tls_encrypt(gatt_tls_cipher_t *cipher, const uint8_t *in, size_t len, uint8_t *out)
{
    int rc = 0;

    //cal encrypt iv
    uint8_t iv[IV_LEN] = { 0 };
    put_be32(iv, cipher->send_seq);
    for (int i = 0; i < IV_LEN; i++) {
        iv[i] ^= cipher->local_base_iv[i];
    }

    //generate add data
    uint8_t add[ADD_LEN];
    put_be32(add, cipher->send_seq);

    //encrypt
    //rc = bt_ccm_encrypt(cipher->key, iv, in, len, add, ADD_LEN, out + CRYPTO_SEQ_LEN, MIC_LEN);
    rc = mbedtls_ccm_encrypt(cipher->key, iv, in, len, add, ADD_LEN, out + CRYPTO_SEQ_LEN, MIC_LEN);
    if (rc == 0) {
        //fill crypto head seq
        put_be32(out, cipher->send_seq);
    } else {
        joyinside_log_err("aes ccm encrypt failed, rc = %d", rc);
    }

    cipher->send_seq++;
    return rc;
}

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
int upper_tls_decrypt(gatt_tls_cipher_t *cipher, const uint8_t *in, size_t len, uint8_t *out)
{
    int rc = 0;
    const uint8_t *p_seq = in + UPPER_MSG_TYPE_LEN;
    uint32_t peer_seq = get_be32(p_seq);

    //cal decrypt iv
    uint8_t iv[IV_LEN] = { 0 };
    put_be32(iv, peer_seq);
    for (int i = 0; i < IV_LEN; i++) {
        iv[i] ^= cipher->peer_base_iv[i];
    }

    //generate add data
    const uint8_t *add = p_seq;

    //decrypt
    rc = mbedtls_ccm_decrypt(cipher->key, iv, p_seq + CRYPTO_SEQ_LEN, len - ENCYRPTED_UPPER_ADDITION_LEN, add, ADD_LEN, out, MIC_LEN);
    if (rc != 0) {
        joyinside_log_err("aes ccm decrypt failed, rc = %d", rc);
    }

    return rc;
}