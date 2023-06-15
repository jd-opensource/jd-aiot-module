#ifndef __HAL_WEBSOCKET_H__
#define __HAL_WEBSOCKET_H__

#include <stdint.h>

int hal_ws_connect(const char *host, int port, const char *path, uint32_t timeout_ms);
void hal_ws_disconnect(int fd);
int hal_ws_write(int fd, const uint8_t *buf, int len, uint32_t timeout_ms);
int hal_ws_write_text(int fd, const uint8_t *buf, int len, uint32_t timeout_ms);
int hal_ws_read(int fd,uint8_t *buf, int len, uint32_t timeout_ms);

int hal_ws_send_close_frame(int fd, uint32_t timeout);
int hal_ws_send_ping_frame(int fd, uint32_t timeout);

#endif
