#ifndef __XCP_HTTP_H__
#define __XCP_HTTP_H__

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  HTTP response body callback
 *
 *         Called once with the complete response body after a successful
 *         request. Return nonzero to fail the request.
 *
 * @param[in]  param           User parameter given to xcp_http_post()
 * @param[in]  buf             Response body buffer, valid only during the call
 * @param[in]  len             Body length in bytes
 * @param[in]  offset          Body offset, always 0 (whole body per call)
 * @param[in]  content_length  Total body length, equal to len
 *
 * @return
 *       - 0   On success
 *       - nonzero to fail the request
 */
typedef int (*xcp_http_recv_cb_t)(void *param, unsigned char *buf, int len, int offset,
                                  int content_length);

/**
 * @brief  Platform HTTP hooks
 *
 *         Every member is optional; a NULL member falls back to the built-in
 *         implementation. A hooks instance registered while a request is in
 *         flight must stay valid until xcp_http_hooks_unregister() is called.
 */
typedef struct {
    /**
     * @brief  Perform an HTTP POST request
     *
     *         Sends the body to the URL and reports the response body through
     *         recv_cb. Only 2xx responses are successful; on success the full
     *         response body is delivered in a single recv_cb call, mirroring
     *         the built-in implementation.
     *
     * @param[in]  url       Request URL, full "http(s)://host[:port]/path"
     * @param[in]  opt_port  Port override, 0 to use the port from the URL
     * @param[in]  headers   Extra request headers as "Key: value\r\n" lines,
     *                       may be NULL
     * @param[in]  body      Request body, may be NULL when body_len is 0
     * @param[in]  body_len  Request body length in bytes
     * @param[in]  recv_cb   Response callback, may be NULL
     * @param[in]  param     Opaque parameter passed to recv_cb
     *
     * @return
     *       - 0   On success (2xx response and recv_cb, if any, returned 0)
     *       - -1  On failure
     */
    int (*post)(const char *url, int opt_port, const char *headers, const char *body,
                int body_len, xcp_http_recv_cb_t recv_cb, void *param);
} xcp_http_hooks_t;

/**
 * @brief  Register platform HTTP hooks
 *
 *         After registration every HTTP POST the library issues goes through
 *         the registered hooks. Call this before xcp_client_start(); while a
 *         request is in flight the hooks must stay valid and must not be
 *         replaced.
 *
 * @param[in]  hooks  Hook table to install, NULL to restore the built-in one
 *
 * @return
 *       - 0   On success
 *       - -1  If hooks contains no function pointer
 */
int xcp_http_hooks_register(const xcp_http_hooks_t *hooks);

/**
 * @brief  Restore the built-in HTTP implementation
 *
 *         Must not be called while a request issued through the custom hooks
 *         is still in flight.
 */
void xcp_http_hooks_unregister(void);

/**
 * @brief  Query whether custom HTTP hooks are installed
 *
 * @return
 *       - 1  When custom hooks are installed
 *       - 0  When the built-in implementation is in use
 */
int xcp_http_hooks_is_registered(void);

/**
 * @brief  Perform an HTTP POST through the active implementation
 *
 *         Routed to the registered hooks when installed, otherwise to the
 *         built-in implementation.
 *
 *         See xcp_http_hooks_t.post for the semantics.
 *
 * @return
 *       - 0   On success
 *       - -1  On failure
 */
int xcp_http_post(const char *url, int opt_port, const char *headers, const char *body,
                  int body_len, xcp_http_recv_cb_t recv_cb, void *param);

#ifdef __cplusplus
}
#endif

#endif
