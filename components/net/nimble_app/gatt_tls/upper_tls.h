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
 * @brief  Encrypt a protocol app-data frame (AES-CCM).
 * @param[in]  in   Plaintext
 * @param[in]  len  Plaintext length
 * @param[out] out  Output at the crypto-seq position; caller adds lower head/tail
 * @return 0 on success, error code otherwise.
 */
int upper_tls_encrypt(gatt_tls_cipher_t *cipher, const uint8_t *in, size_t len, uint8_t *out);

/**
 * @brief  Decrypt a CCM frame back to app data.
 * @param[in]  in   Ciphertext (seq + data + MIC)
 * @param[in]  len  Ciphertext length
 * @param[out] out  Plaintext buffer (len - ENCYRPTED_UPPER_ADDITION_LEN)
 * @return 0 on success, error code otherwise.
 */
int upper_tls_decrypt(gatt_tls_cipher_t *cipher, const uint8_t *in, size_t len, uint8_t *out);

void upper_trans_recv(int conn_id, const uint8_t *data, size_t len);

#endif
