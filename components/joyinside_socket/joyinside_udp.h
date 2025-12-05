#ifndef __JOYINSIDE_UDP_H__
#define __JOYINSIDE_UDP_H__

// client
int joyinside_udp_connect(const char *host, unsigned short port);
void joyinside_udp_disconnect(int fd);
int joyinside_udp_write(int fd, const unsigned char *p_data, unsigned int datalen);
int joyinside_udp_read(int fd, unsigned char *p_data, unsigned int datalen);
int joyinside_udp_read_timeout(int fd, unsigned char *p_data, unsigned int datalen, unsigned int timeout_ms);


// server
int joyinside_udp_bind(const char *host, unsigned short port);
int joyinside_udp_read_timeout_peer(int fd, unsigned char *p_data, unsigned int datalen, unsigned int timeout_ms,
                                char *recv_ip_addr, unsigned char recv_addr_len, unsigned short *recv_port);
int joyinside_udp_writeto(int fd, const unsigned char *p_data, unsigned int datalen, char *host, unsigned short port);
void joyinside_udp_close(int fd);

#endif
