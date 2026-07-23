/*
 * http_util.h — small HTTP download/POST helper over esp_http_client.
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Receive callback: invoked with a chunk of the response body. Return 0 to
   continue, non-zero to abort the transfer. */
typedef int (*http_util_recv_cb_t)(void *param, unsigned char *buf, int len, int offset, int content_length);

/**
 * @brief  Streaming GET download (optionally resuming with a Range request)
 *
 * @param[in]  url          Target URL (https uses the IDF cert bundle)
 * @param[in]  range_start  0 = full GET; >0 = Range resume (requires 206)
 * @param[in]  cb           Per-chunk callback (non-zero return aborts)
 * @param[in]  param        Opaque pointer passed to cb
 *
 * @return 0 on complete download; <0 on connect/read error or callback abort
 */
int http_util_download(const char *url, long range_start, http_util_recv_cb_t cb, void *param);

/**
 * @brief  POST a body and deliver the full response to cb in one call
 *
 * @param[in]  url       Target URL
 * @param[in]  headers   "K: V\r\nK2: V2\r\n" multi-line header string, or NULL
 * @param[in]  body      Request body (may be NULL if body_len is 0)
 * @param[in]  body_len  Request body length
 * @param[in]  cb        Response callback (offset=0, content_length=total)
 * @param[in]  param     Opaque pointer passed to cb
 *
 * @return 0 on HTTP 2xx (cb result does not affect this); <0 on error
 */
int http_util_post(const char *url, const char *headers, const char *body, int body_len,
                   http_util_recv_cb_t cb, void *param);

#ifdef __cplusplus
}
#endif
