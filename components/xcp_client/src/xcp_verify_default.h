#ifndef __XCP_VERIFY_DEFAULT_H__
#define __XCP_VERIFY_DEFAULT_H__

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Length of a Curve25519 / Ed25519 key in bytes */
#define XCP_KEY_LEN         32
/* Length of an Ed25519 signature in bytes */
#define XCP_SIG_LEN         64
/* Length of an encrypted signature: 64-byte signature plus 16-byte MAC */
#define XCP_ENC_SIG_LEN     80

/**
 * @brief  Create the initialize message of the key-pair verify handshake
 *
 * @param[out]  buf        Output buffer, NUL terminated on success
 * @param[in]   len        Capacity of buf in bytes
 * @param[in]   timestamp  Message timestamp, embedded in the message id
 *
 * @return
 *       - >=0  Message length in bytes, excluding the terminator
 *       - -1   If buf is NULL, len is too small, or formatting is truncated
 */
int init_message_create(char *buf, int len, unsigned int timestamp);

/**
 * @brief  Create the verify-start message carrying the session public key
 *
 * @param[out]  buf         Output buffer, NUL terminated on success
 * @param[in]   len         Capacity of buf in bytes
 * @param[in]   timestamp   Message timestamp, embedded in the message id
 * @param[in]   public_key  Base64 session public key
 *
 * @return
 *       - >=0  Message length in bytes, excluding the terminator
 *       - -1   If an argument is NULL, len is too small, or formatting is truncated
 */
int verify_start_message_create(char *buf, int len, unsigned int timestamp, const char *public_key);

/**
 * @brief  Create the verify-finish message with encrypted identity fields
 *
 * @param[out]  buf              Output buffer, NUL terminated on success
 * @param[in]   len              Capacity of buf in bytes
 * @param[in]   timestamp        Message timestamp, embedded in the message id
 * @param[in]   did              Base64 encrypted device id
 * @param[in]   dev_type         Base64 encrypted device type
 * @param[in]   signature_base64 Base64 encrypted device signature
 *
 * @return
 *       - >=0  Message length in bytes, excluding the terminator
 *       - -1   If an argument is NULL, len is too small, or formatting is truncated
 */
int verify_finish_message_create(char *buf, int len, unsigned int timestamp, const char *did, const char *dev_type,
                                 const char *signature_base64);

/**
 * @brief  Create the PSK-mode handshake message
 *
 *         Only available when the transport is compiled in
 *         XCP_TLS_PSK_MODE.
 *
 * @param[out]  buf         Output buffer, NUL terminated on success
 * @param[in]   len         Capacity of buf in bytes
 * @param[in]   timestamp   Message timestamp, embedded in the message id
 * @param[in]   did         Device id
 * @param[in]   dev_type    Device type URN
 * @param[in]   product_id  Numeric product id, embedded as a string
 *
 * @return
 *       - >=0  Message length in bytes, excluding the terminator
 *       - -1   If an argument is NULL, len is too small, or formatting is truncated
 */
int xcp_tls_psk_handshake_message_create(char *buf, int len, unsigned int timestamp, const char *did,
                                         const char *dev_type, int product_id);

/**
 * @brief  Verify the server reply to the initialize message
 *
 *         The reply is valid only when its method, type and id match the
 *         initialize request built with the same timestamp.
 *
 * @param[in]  buf        Server message, not required to be NUL terminated
 * @param[in]  len        Message length in bytes
 * @param[in]  timestamp  Timestamp used when creating the request, echoed in its id
 *
 * @return
 *       - 0   If the message is a valid initialize result
 *       - -1  On parse failure or unexpected method, type or id
 */
int server_init_message_check(const char *buf, int len, unsigned int timestamp);

/**
 * @brief  Verify the server reply to the verify-start message
 *
 *         The reply is valid only when its method, type and id match the
 *         verify-start request built with the same timestamp.
 *         On success the server session public key and encrypted signature
 *         are returned as heap strings; the caller must free() both.
 *         On failure both outputs are set to NULL and nothing is allocated.
 *
 * @param[in]   buf                Server message, not required to be NUL terminated
 * @param[in]   len                Message length in bytes
 * @param[in]   timestamp          Timestamp used when creating the request, echoed in its id
 * @param[out]  server_pub_key     Base64 server session public key, caller frees
 * @param[out]  server_signature   Base64 encrypted server signature, caller frees
 *
 * @return
 *       - 0   If the message is a valid verify-start result
 *       - -1  On parse failure, unexpected method, type or id, or allocation failure
 */
int server_verify_start_message_check(const char *buf, int len, unsigned int timestamp, char **server_pub_key,
                                      char **server_signature);

/**
 * @brief  Verify the server reply to the verify-finish message
 *
 *         The reply is valid only when its method, type and id match the
 *         verify-finish request built with the same timestamp.
 *
 * @param[in]  buf        Server message, not required to be NUL terminated
 * @param[in]  len        Message length in bytes
 * @param[in]  timestamp  Timestamp used when creating the request, echoed in its id
 *
 * @return
 *       - 0   If the message is a valid verify-finish result
 *       - -1  On parse failure or unexpected method, type or id
 */
int server_verify_finish_check(const char *buf, int len, unsigned int timestamp);

/**
 * @brief  Verify the server reply to the PSK-mode handshake message
 *
 *         The reply is valid only when its method, type and id match the
 *         handshake request built with the same timestamp.
 *         Only available when the transport is compiled in
 *         XCP_TLS_PSK_MODE.
 *
 * @param[in]  buf        Server message, not required to be NUL terminated
 * @param[in]  len        Message length in bytes
 * @param[in]  timestamp  Timestamp used when creating the request, echoed in its id
 *
 * @return
 *       - 0   If the message is a valid handshake result
 *       - -1  On parse failure or unexpected method, type or id
 */
int xcp_tls_psk_handshake_verify_check(const char *buf, int len, unsigned int timestamp);

/**
 * @brief  Generate a Curve25519 key pair for the session
 *
 *         The secret key is drawn from the mbedTLS entropy pool; on failure
 *         both output buffers are zeroized.
 *
 * @param[out]  public_key  32-byte session public key
 * @param[out]  secret_key  32-byte session secret key
 *
 * @return
 *       - 0    On success
 *       - !=0  mbedTLS error code from seeding or the random generator
 */
int curve25519_create_key(unsigned char public_key[XCP_KEY_LEN], unsigned char secret_key[XCP_KEY_LEN]);

/**
 * @brief  Derive the Curve25519 shared key from a secret and public key
 *
 * @param[in]   secret_key     32-byte local session secret key
 * @param[in]   server_pub_key 32-byte peer session public key
 * @param[out]  share_key      32-byte shared secret
 */
void curve25519_generate_shared_key(unsigned char secret_key[XCP_KEY_LEN],
                                    const unsigned char server_pub_key[XCP_KEY_LEN],
                                    unsigned char share_key[XCP_KEY_LEN]);

/**
 * @brief  Derive the handshake verify key from the shared key
 *
 *         HKDF-SHA512 with the session-verify salt and info strings.
 *         On failure the output buffer is zeroized.
 *
 * @param[in]   share_key   32-byte shared secret
 * @param[out]  verify_key  32-byte key for encrypting handshake fields
 *
 * @return
 *       - 0    On success
 *       - !=0  mbedTLS error code if HKDF fails
 */
int hkdf_sha512_generate_verify_key(const unsigned char share_key[XCP_KEY_LEN],
                                    unsigned char verify_key[XCP_KEY_LEN]);

/**
 * @brief  Derive the two session encryption keys from the shared key
 *
 *         HKDF-SHA512 with the session-encryption salt and direction-specific
 *         info strings. On failure both output buffers are zeroized and
 *         neither key is usable.
 *
 * @param[in]   share_key    32-byte shared secret
 * @param[out]  srv_to_dev   32-byte server-to-device session key
 * @param[out]  dev_to_srv   32-byte device-to-server session key
 *
 * @return
 *       - 0    On success
 *       - !=0  mbedTLS error code from the first failing derivation
 */
int hkdf_sha512_generate_encrypt_keys(const unsigned char share_key[XCP_KEY_LEN],
                                      unsigned char srv_to_dev[XCP_KEY_LEN],
                                      unsigned char dev_to_srv[XCP_KEY_LEN]);

/**
 * @brief  Decrypt and authenticate the server signature
 *
 * @param[in]   verify_key  32-byte handshake verify key
 * @param[in]   signature   80-byte encrypted signature: 64-byte ciphertext plus 16-byte MAC
 * @param[out]  out_sig     64-byte decrypted signature
 *
 * @return
 *       - 0    On success
 *       - !=0  mbedTLS error code if authentication or decryption fails
 */
int chacha20Poly1305_decode_signature(unsigned char verify_key[XCP_KEY_LEN],
                                      const unsigned char signature[XCP_ENC_SIG_LEN],
                                      unsigned char out_sig[XCP_SIG_LEN]);

/**
 * @brief  Encrypt and authenticate the device signature
 *
 * @param[in]   verify_key  32-byte handshake verify key
 * @param[in]   signature   64-byte device signature
 * @param[out]  out_sig     80-byte output: 64-byte ciphertext plus 16-byte MAC
 *
 * @return
 *       - 0    On success
 *       - !=0  mbedTLS error code on failure
 */
int chacha20Poly1305_encode_signature(unsigned char verify_key[XCP_KEY_LEN],
                                      const unsigned char signature[XCP_SIG_LEN],
                                      unsigned char out_sig[XCP_ENC_SIG_LEN]);

/**
 * @brief  Encrypt and authenticate an arbitrary handshake field
 *
 *         Used for the device id and device type of the verify-finish
 *         message. The output buffer needs len + 16 bytes.
 *
 * @param[in]   verify_key  32-byte handshake verify key
 * @param[in]   field       Plaintext field bytes
 * @param[in]   len         Field length in bytes
 * @param[out]  out         Ciphertext followed by the 16-byte MAC
 *
 * @return
 *       - 0    On success
 *       - !=0  mbedTLS error code on failure
 */
int chacha20Poly1305_encode_field(unsigned char verify_key[XCP_KEY_LEN], const unsigned char *field, int len,
                                  unsigned char *out);

/**
 * @brief  Verify a server Ed25519 signature over both session public keys
 *
 * @param[in]  our_pk     32-byte local session public key
 * @param[in]  srv_pk     32-byte server session public key
 * @param[in]  srvLTPK    32-byte server long-term public key
 * @param[in]  signature  64-byte decrypted server signature
 *
 * @return
 *       - 1   If the signature is valid
 *       - 0   If the signature is invalid
 */
int ed25519_verify_signature(const unsigned char our_pk[XCP_KEY_LEN], const unsigned char srv_pk[XCP_KEY_LEN],
                             const unsigned char srvLTPK[XCP_KEY_LEN], const unsigned char signature[XCP_SIG_LEN]);

/**
 * @brief  Sign both session public keys with the device long-term key
 *
 * @param[in]   our_pk     32-byte local session public key
 * @param[in]   srv_pk     32-byte server session public key
 * @param[in]   devLTPK    32-byte device long-term public key
 * @param[in]   devLTSK    32-byte device long-term secret key
 * @param[out]  signature  64-byte device signature
 */
void ed25519_generate_signature(const unsigned char our_pk[XCP_KEY_LEN], const unsigned char srv_pk[XCP_KEY_LEN],
                                const unsigned char devLTPK[XCP_KEY_LEN], const unsigned char devLTSK[XCP_KEY_LEN],
                                unsigned char signature[XCP_SIG_LEN]);

#ifdef __cplusplus
}
#endif

#endif
