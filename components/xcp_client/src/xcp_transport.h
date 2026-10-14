#ifndef __XCP_TRANSPORT_H__
#define __XCP_TRANSPORT_H__

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Maximum plaintext payload of one xcp_write() call. In key-pair mode the
 * encrypted frame (payload plus 16-byte MAC) must stay within 4096 bytes. */
#define XCP_MAX_PAYLOAD_LEN         4080

/**
 * @brief  Device identity and credentials for one XCP transport
 *
 *         Which members are required depends on the compiled connection mode
 *         (see XCP_CONNECT_MODE in xcp_client.h). did and dev_type are copied
 *         by xcp_new(); every other member is retained as a pointer and must
 *         remain valid until xcp_free() is called.
 */
typedef struct {
    const char  *ServerLTPK;    /*!< Server long-term public key, base64 (key-pair mode only) */
    const char  *DeviceLTPK;    /*!< Device long-term public key, base64 (key-pair mode only) */
    const char  *DeviceLTSK;    /*!< Device long-term secret key, base64 (key-pair mode only) */
    const char  *did;           /*!< Device id */
    const char  *dev_type;      /*!< Device type URN */
    const char  *dev_cert;      /*!< Device certificate PEM (certificate mode only) */
    const char  *dev_prvi_key;  /*!< Device private key PEM (certificate mode only) */
    const char  *psk;           /*!< Pre-shared key (PSK mode only) */
    const char  *psk_id;        /*!< PSK identity, typically "<did>::device-id" (PSK mode only) */
    int          product_id;    /*!< Product id of the PSK handshake message (PSK mode only) */
} dev_info_t;

/**
 * @brief  Create an XCP transport
 *
 *         Copies the device identity and retains the credential pointers of
 *         dev_info. No connection is made until xcp_connect() is called.
 *
 * @param[in]  dev_info  Device identity and credentials, must not be NULL
 *
 * @return
 *       - Non-NULL  Transport handle on success
 *       - NULL      If dev_info is invalid or allocation fails
 */
void *xcp_new(const dev_info_t *dev_info);

/**
 * @brief  Destroy a transport and release all resources
 *
 *         Disconnects the websocket if still connected and frees the handle.
 *         The handle must not be reused afterwards.
 *
 * @param[in]  ctx  Transport handle returned by xcp_new(), may be NULL
 */
void xcp_free(void *ctx);

/**
 * @brief  Connect to the access point and run the mode handshake
 *
 *         Establishes the websocket (with TLS where the connection mode
 *         requires it) and performs the key-pair verify or PSK handshake.
 *         On failure the websocket is closed again and the transport stays
 *         disconnected.
 *
 * @note   Blocking; every network operation waits at most timeout_ms and the
 *         handshake consists of several round trips. It runs on the caller's
 *         stack and uses roughly 1 KiB in PSK mode.
 *         Not thread-safe; callers must serialize per handle.
 *
 * @param[in]  ctx         Transport handle returned by xcp_new()
 * @param[in]  url         Access point URL, in the form "host[:port]/path"
 * @param[in]  opt_port    Port override, 0 to use the port from the URL
 * @param[in]  timeout_ms  Timeout per network operation in milliseconds
 *
 * @return
 *       - 0   On success
 *       - -1  If an argument is NULL, mode-required credentials are missing,
 *             the websocket connect fails, or the handshake fails
 */
int xcp_connect(void *ctx, const char *url, int opt_port, uint32_t timeout_ms);

/**
 * @brief  Close the connection
 *
 *         Closes the websocket if connected. Safe to call on an already
 *         disconnected transport.
 *
 * @param[in]  ctx  Transport handle returned by xcp_new(), may be NULL
 */
void xcp_disconnect(void *ctx);

/**
 * @brief  Send one application payload
 *
 *         In key-pair mode the payload is encrypted and authenticated with
 *         the session key and sent as a binary frame; other modes send it
 *         unchanged as a text frame.
 *
 * @note   Not thread-safe; callers must serialize per handle.
 *
 * @param[in]  ctx         Transport handle returned by xcp_new()
 * @param[in]  buf         Payload buffer
 * @param[in]  len         Payload length in bytes, at most XCP_MAX_PAYLOAD_LEN
 * @param[in]  timeout_ms  Timeout in milliseconds
 *
 * @return
 *       - 0   On success
 *       - -1  On invalid arguments, encryption failure, or write failure
 */
int xcp_write(void *ctx, const unsigned char *buf, int len, uint32_t timeout_ms);

/**
 * @brief  Read one application payload
 *
 *         In key-pair mode the received frame is authenticated and decrypted
 *         with the session key; other modes return the text frame payload
 *         unchanged.
 *
 * @note   Not thread-safe; callers must serialize per handle.
 *
 * @param[in]   ctx         Transport handle returned by xcp_new()
 * @param[out]  buf         Output buffer for the payload
 * @param[in]   len         Capacity of buf in bytes
 * @param[in]   timeout_ms  Timeout in milliseconds
 *
 * @return
 *       - >=0  Number of payload bytes read, 0 when no data arrived within
 *              the timeout
 *       - <0   On transport error; in key-pair mode a frame that fails
 *              authentication returns the mbedTLS error code
 */
int xcp_read(void *ctx, unsigned char *buf, int len, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif

#endif
