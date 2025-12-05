#ifndef __JOYINSIDE_TCP_H__
#define __JOYINSIDE_TCP_H__

#include <stdint.h>

int joyinside_tcp_connect(const char *host, uint16_t port, uint32_t timeout_ms);
int joyinside_tcp_disconnect(int fd);
int joyinside_tcp_write(int fd, const unsigned char *buf, uint32_t len, uint32_t timeout_ms);
int joyinside_tcp_read(int fd, unsigned char *buf, uint32_t len, uint32_t timeout_ms);
int joyinside_tcp_read_len(int fd, unsigned char *buf, uint32_t len, uint32_t timeout_ms);

#endif
