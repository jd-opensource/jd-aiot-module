#ifndef __HAL_HTTP_H__
#define __HAL_HTTP_H__

typedef int (*hal_http_recv_cb_t)(void *param, unsigned char *buf, int len, int offset, int content_length);
int hal_http_download(const char *url, int opt_port, int offset, int size, hal_http_recv_cb_t recv_cb, void *param);

typedef int (*hal_http_send_cb_t)(void *param, unsigned char *buf, int buf_len, int offset);
int hal_http_upload(const char *url, int opt_port, int content_length, hal_http_send_cb_t send_cb, void *param);

#endif
