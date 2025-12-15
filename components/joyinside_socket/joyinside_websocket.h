#ifndef __JOYINSIDE_WEBSOCKET_H__
#define __JOYINSIDE_WEBSOCKET_H__

#include "joyinside_tls.h"

void *joyinside_ws_default_connect(const char *url);
void *joyinside_ws_connect(const char *url, int opt_port, tls_param_t *tls_param, uint32_t timeout_ms);
void joyinside_ws_disconnect(void *ctx);
int joyinside_ws_write(void *ctx, const uint8_t *buf, int len, uint32_t timeout_ms);
int joyinside_ws_write_text(void *ctx, const uint8_t *buf, int len, uint32_t timeout_ms);
int joyinside_ws_read(void *ctx, uint8_t *buf, int len, uint32_t timeout_ms);

int joyinside_ws_send_close_frame(void *ctx, uint32_t timeout_ms);
int joyinside_ws_send_ping_frame(void *ctx, uint32_t timeout_ms);

int joyinside_ws_fd(void *ctx);

#endif
