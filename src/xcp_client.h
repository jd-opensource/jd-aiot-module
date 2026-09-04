#ifndef __XCP_CLIENT_H__
#define __XCP_CLIENT_H__

#include <stddef.h>
#include <stdint.h>

#include "xiot_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XCP_KEY_PAIR_MODE  (0)  /* Application-layer Curve25519 + Ed25519 handshake */
#define XCP_TLS_PSK_MODE   (1)  /* TLS with pre-shared key */
#define XCP_TLS_CRT_MODE   (2)  /* Mutual TLS with device certificate */

#define XCP_CONNECT_MODE   XCP_TLS_CRT_MODE

#if (XCP_CONNECT_MODE == XCP_TLS_CRT_MODE)

#define XCP_CA_CRT_PEM                                                 \
    "-----BEGIN CERTIFICATE-----\n"                                      \
    "MIIBiDCCAS+gAwIBAgIBATAKBggqhkjOPQQDAjAkMQswCQYDVQQGEwJDTjEVMBMG\n" \
    "A1UECgwMSkQgWElPVCBST09UMCAXDTI1MDkwOTA3MDE0M1oYDzMwMjUwMTEwMDcw\n" \
    "MTQzWjAkMQswCQYDVQQGEwJDTjEVMBMGA1UECgwMSkQgWElPVCBST09UMFkwEwYH\n" \
    "KoZIzj0CAQYIKoZIzj0DAQcDQgAEr0NsWK2KMG9Qy1VacR0nkmZrDslVxCdaWSbo\n" \
    "e/fZAJH4T3kjlxEnthMZxb7zkS8eVIPboWggxOyY8aoJ8Wh+2qNQME4wHQYDVR0O\n" \
    "BBYEFDZSeSlhAyvS6y9GHB+UYLUYs/y7MB8GA1UdIwQYMBaAFDZSeSlhAyvS6y9G\n" \
    "HB+UYLUYs/y7MAwGA1UdEwQFMAMBAf8wCgYIKoZIzj0EAwIDRwAwRAIgNlPIWQSm\n" \
    "ZNSlrx1NOivE0M7bsuk5Xi9h/lI4lZDYUI8CIAOzIiNc6t6zkcpHay1RrHnE4/Q3\n" \
    "bRVmAkynOYBRnsjH\n" \
    "-----END CERTIFICATE-----\n"

#endif

/* Length of the packet id buffer used by xcp_client_get_packet_id() */
#define XCP_PACKET_ID_LEN  22

/**
 * @brief  Cloud message callback
 *
 *         Invoked from the client thread for every received message that is
 *         not consumed by the client itself (ping, byebye, ...). The message
 *         is freed right after the callback returns.
 *
 * @param[in]  ctx    Client handle returned by xcp_client_new()
 * @param[in]  msg    Parsed cloud message, valid only during the callback
 * @param[in]  param  User parameter registered with xcp_client_register_notify()
 */
typedef void (*xcp_msg_cb_t)(void *ctx, xiot_cloud_msg_t *msg, void *param);

/**
 * @brief  Connection event callback
 *
 * @param[in]  param       User parameter registered with xcp_client_register_notify()
 * @param[in]  is_connect  1 when connected, 0 when disconnected
 */
typedef void (*xcp_connect_evt_cb_t)(void *param, int is_connect);

/**
 * @brief  Create an XCP client instance
 *
 *         Allocates the client context and the underlying transport. No
 *         connection is made until xcp_client_start() is called.
 *
 * @param[in]  did       Device identifier, copied internally
 * @param[in]  dev_type  Device type URN, copied internally
 * @param[in]  dev_crt   Device certificate in PEM format, required in XCP_TLS_CRT_MODE;
 *                       the pointer is retained (not copied) and must remain
 *                       valid until xcp_client_delete()
 * @param[in]  dev_key   Device private key in PEM format, same ownership as dev_crt
 *
 * @return
 *       - Non-NULL  Client handle on success
 *       - NULL      If an argument is invalid or allocation fails
 */
void *xcp_client_new(const char *did, const char *dev_type, const char *dev_crt, const char *dev_key);

/**
 * @brief  Destroy a client and release all resources
 *
 *         Stops the client thread and frees the handle. The handle must not
 *         be reused afterwards. Calling this function from a callback
 *         registered on this client is not allowed; the function only
 *         requests a stop and leaves the handle valid for later deletion by
 *         another thread.
 *
 * @param[in]  ctx  Client handle returned by xcp_client_new(), may be NULL
 */
void xcp_client_delete(void *ctx);

/**
 * @brief  Set the access point URL
 *
 *         Must be called while the client is stopped (before
 *         xcp_client_start() or after the thread has been joined). The
 *         URL is copied and may be changed again between restarts.
 *         Calling it while the client thread is running fails.
 *
 * @param[in]  ctx        Client handle returned by xcp_client_new()
 * @param[in]  url        Access point URL, in the form "host[:port]/path"
 * @param[in]  opt_port   Port override, 0 to use the port from the URL
 *
 * @return
 *       - 0   On success
 *       - -1  If ctx or url is NULL, the URL copy fails, or the client
 *             thread is running
 */
int xcp_client_set_url(void *ctx, const char *url, int opt_port);

/**
 * @brief  Register message and connection callbacks
 *
 * @param[in]  ctx          Client handle returned by xcp_client_new()
 * @param[in]  msg_cb       Cloud message callback, may be NULL
 * @param[in]  connect_cb   Connection event callback, may be NULL
 * @param[in]  param        User parameter passed to the callbacks
 */
void xcp_client_register_notify(void *ctx, xcp_msg_cb_t msg_cb, xcp_connect_evt_cb_t connect_cb, void *param);

/**
 * @brief  Start the client thread
 *
 *         The thread connects to the access point URL and keeps the
 *         connection alive, reconnecting automatically on failures.
 *
 * @param[in]  ctx  Client handle returned by xcp_client_new()
 *
 * @return
 *       - 0   On success, or if the client is already running
 *       - -1  If the URL is not set, thread creation fails, or the previous
 *             client thread was stopped from within itself and has not been
 *             joined yet (call xcp_client_stop() from another thread first)
 */
int xcp_client_start(void *ctx);

/**
 * @brief  Stop the client thread and disconnect
 *
 *         Blocks until the client thread has exited and has been joined.
 *         When called from the client thread itself (e.g. from a callback),
 *         only a stop request is made: the thread exits by itself afterwards
 *         and must be joined by a later xcp_client_stop() or
 *         xcp_client_delete() call from another thread, before the client
 *         may be restarted. Concurrent calls from other threads wait for the
 *         in-progress join to finish.
 *
 * @param[in]  ctx  Client handle returned by xcp_client_new()
 */
void xcp_client_stop(void *ctx);

/**
 * @brief  Query the connection state
 *
 * @param[in]  ctx  Client handle returned by xcp_client_new()
 *
 * @return
 *       - 1  When connected
 *       - 0  When disconnected, or if ctx is NULL
 */
int xcp_client_is_connected(void *ctx);

/**
 * @brief  Generate a packet id for request/response correlation
 *
 *         The id has the form "<timestamp>#<sequence>".
 *
 * @param[in]   ctx  Client handle returned by xcp_client_new()
 * @param[out]  id   Output buffer of XCP_PACKET_ID_LEN bytes, NUL terminated
 *                   on success
 *
 * @return
 *       - 0   On success
 *       - -1  If not connected or the formatted id does not fit
 */
int xcp_client_get_packet_id(void *ctx, char id[XCP_PACKET_ID_LEN]);

/**
 * @brief  Send a protocol message as JSON
 *
 * @param[in]  ctx   Client handle returned by xcp_client_new()
 * @param[in]  data  Message in cJSON tree form, not modified or freed
 *
 * @return
 *       - 0   On success
 *       - -1  If not connected, serialization fails, or the write fails
 */
int xcp_client_send(void *ctx, cJSON *data);

/**
 * @brief  Send raw payload bytes
 *
 * @param[in]  ctx   Client handle returned by xcp_client_new()
 * @param[in]  data  Payload buffer
 * @param[in]  len   Payload length in bytes
 *
 * @return
 *       - 0   On success
 *       - -1  If not connected or the write fails
 */
int xcp_client_send_raw(void *ctx, const uint8_t *data, int len);

/**
 * @brief  Generate the SHA-512 AccessKey from a hex-encoded original key
 *
 * @param[in]   original        Original key as an even-length hex string,
 *                              at most 128 characters
 * @param[out]  accesskey       Output buffer for the AccessKey, a 128
 *                              character lowercase hex string
 * @param[in]   accesskey_size  Size of accesskey, at least 129 bytes
 *
 * @return
 *       - 0   On success
 *       - -1  If arguments are NULL, original is not a valid hex string,
 *             or accesskey_size is too small
 */
int xcp_client_generate_accesskey(const char *original, char *accesskey, size_t accesskey_size);

#ifdef __cplusplus
}
#endif

#endif
