#ifndef __XCP_WS_H__
#define __XCP_WS_H__

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  TLS credentials of a websocket connection
 *
 *         All members are borrowed pointers and must remain valid until the
 *         connection established with them is closed. String members are
 *         NUL terminated; the *_len members count the terminating NUL, which
 *         is what mbedtls_x509_crt_parse() expects for PEM input.
 */
typedef struct {
    const char  *ca_crt;          /*!< CA certificate PEM, NULL to skip verification */
    size_t       ca_crt_len;      /*!< Size of ca_crt including the terminating NUL */
    const char  *dev_crt;         /*!< Device certificate PEM (mutual TLS), optional */
    size_t       dev_crt_len;     /*!< Size of dev_crt including the terminating NUL */
    const char  *private_key;     /*!< Device private key PEM, paired with dev_crt */
    size_t       private_key_len; /*!< Size of private_key including the terminating NUL */
    const char  *psk;             /*!< Pre-shared key (PSK mode) */
    size_t       psk_len;         /*!< Size of psk including the terminating NUL */
    const char  *psk_id;          /*!< PSK identity string (PSK mode) */
    size_t       psk_id_len;      /*!< Size of psk_id including the terminating NUL */
} xcp_ws_tls_param_t;

/**
 * @brief  Platform websocket hooks
 *
 *         Every member is optional; a NULL member falls back to the built-in
 *         implementation. A hooks instance registered while any connection is
 *         open must stay valid until xcp_ws_hooks_unregister() is called.
 */
typedef struct {
    /**
     * @brief  Connect to a websocket endpoint
     *
     *         Establishes the transport (TCP or TLS per tls_param and the URL
     *         scheme) and completes the websocket handshake.
     *
     * @param[in]  url         Endpoint URL, "ws://host[:port]/path" or
     *                         "wss://host[:port]/path"
     * @param[in]  opt_port    Port override, 0 to use the port from the URL
     * @param[in]  tls_param   TLS credentials, NULL for plain TCP
     * @param[in]  timeout_ms  Timeout per network operation in milliseconds
     *
     * @return
     *       - Non-NULL  Connection handle
     *       - NULL      On failure
     */
    void *(*connect)(const char *url, int opt_port, const xcp_ws_tls_param_t *tls_param,
                     uint32_t timeout_ms);

    /**
     * @brief  Close a connection and release its resources
     *
     * @param[in]  ctx  Connection handle returned by connect()
     */
    void (*disconnect)(void *ctx);

    /**
     * @brief  Send one binary frame
     *
     * @param[in]  ctx         Connection handle
     * @param[in]  buf         Payload buffer
     * @param[in]  len         Payload length in bytes
     * @param[in]  timeout_ms  Timeout in milliseconds
     *
     * @return
     *       - 0   On success
     *       - -1  On failure
     */
    int (*write)(void *ctx, const uint8_t *buf, int len, uint32_t timeout_ms);

    /**
     * @brief  Send one text frame
     *
     * @param[in]  ctx         Connection handle
     * @param[in]  buf         Payload buffer
     * @param[in]  len         Payload length in bytes
     * @param[in]  timeout_ms  Timeout in milliseconds
     *
     * @return
     *       - 0   On success
     *       - -1  On failure
     */
    int (*write_text)(void *ctx, const uint8_t *buf, int len, uint32_t timeout_ms);

    /**
     * @brief  Read one frame payload
     *
     *         Control frames (ping/pong/close) are handled internally and
     *         never surfaced to the caller.
     *
     * @param[in]   ctx         Connection handle
     * @param[out]  buf         Output buffer for the payload
     * @param[in]   len         Capacity of buf in bytes
     * @param[in]   timeout_ms  Timeout in milliseconds
     *
     * @return
     *       - >=0  Payload bytes read; 0 when no frame arrived within the timeout
     *       - -1   On connection or protocol error
     */
    int (*read)(void *ctx, uint8_t *buf, int len, uint32_t timeout_ms);
} xcp_ws_hooks_t;

/**
 * @brief  Register platform websocket hooks
 *
 *         After registration every connection the library opens goes through
 *         the registered hooks. Call this before xcp_client_start(); while any
 *         connection is open the hooks must stay valid and must not be
 *         replaced.
 *
 * @param[in]  hooks  Hook table to install, NULL to restore the built-in one
 *
 * @return
 *       - 0   On success
 *       - -1  If hooks contains no function pointer
 */
int xcp_ws_hooks_register(const xcp_ws_hooks_t *hooks);

/**
 * @brief  Restore the built-in websocket implementation
 *
 *         Must not be called while any connection opened through the custom
 *         hooks is still alive.
 */
void xcp_ws_hooks_unregister(void);

/**
 * @brief  Query whether custom hooks are installed
 *
 * @return
 *       - 1  When custom hooks are installed
 *       - 0  When the built-in implementation is in use
 */
int xcp_ws_hooks_is_registered(void);

/**
 * @brief  Connect to a websocket endpoint through the active implementation
 *
 *         Routed to the registered hooks when installed, otherwise to the
 *         built-in implementation.
 *
 *         See xcp_ws_hooks_t.connect for the semantics.
 *
 * @return
 *       - Non-NULL  Connection handle
 *       - NULL      On failure
 */
void *xcp_ws_connect(const char *url, int opt_port, const xcp_ws_tls_param_t *tls_param, uint32_t timeout_ms);

/**
 * @brief  Close a connection through the active implementation
 *
 * @param[in]  ctx  Connection handle returned by xcp_ws_connect()
 */
void xcp_ws_disconnect(void *ctx);

/**
 * @brief  Send one binary frame through the active implementation
 *
 * @return
 *       - 0   On success
 *       - -1  On failure
 */
int xcp_ws_write(void *ctx, const uint8_t *buf, int len, uint32_t timeout_ms);

/**
 * @brief  Send one text frame through the active implementation
 *
 * @return
 *       - 0   On success
 *       - -1  On failure
 */
int xcp_ws_write_text(void *ctx, const uint8_t *buf, int len, uint32_t timeout_ms);

/**
 * @brief  Read one frame payload through the active implementation
 *
 * @return
 *       - >=0  Payload bytes read; 0 when no frame arrived within the timeout
 *       - -1   On connection or protocol error
 */
int xcp_ws_read(void *ctx, uint8_t *buf, int len, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif

#endif
