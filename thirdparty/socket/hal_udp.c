#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hal_log.h"
#include <sys/select.h>
#include <netinet/in.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

int HAL_UDP_Connect(const char *host, unsigned short port)
{
    int             ret;
    struct addrinfo hints, *addr_list, *cur;
    int             fd = 0;

    char port_str[6] = {0};
    snprintf(port_str, 6, "%d", port);

    memset((char *)&hints, 0x00, sizeof(hints));
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_family   = AF_INET;
    hints.ai_protocol = IPPROTO_UDP;

    hal_log_debug("udp connect to [%s:%d]", host, port);

    if (getaddrinfo(host, port_str, &hints, &addr_list) != 0) {
        hal_log_err("getaddrinfo error,errno:%s", strerror(errno));
        return -1;
    }

    for (cur = addr_list; cur != NULL; cur = cur->ai_next) {
        fd = socket(cur->ai_family, cur->ai_socktype, cur->ai_protocol);
        if (fd < 0) {
            ret = -1;
            continue;
        }

        if (0 == connect(fd, cur->ai_addr, cur->ai_addrlen)) {
            ret = fd;
            break;
        }

        close(fd);
        ret = -1;
    }

    if (ret < 0) {
        hal_log_err("fail to establish udp");
    } else {
        hal_log_debug("success to establish udp, fd=%d", ret);
    }

    freeaddrinfo(addr_list);
    return ret;
}

void HAL_UDP_Disconnect(int fd)
{
    close(fd);
}

int HAL_UDP_Write(int fd, const unsigned char *p_data, unsigned int datalen)
{
    return send(fd, (char *)p_data, (int)datalen, 0);
}

int HAL_UDP_Read(int fd, unsigned char *p_data, unsigned int datalen)
{
    return (int)read(fd, p_data, datalen);
}

int HAL_UDP_ReadTimeout(int fd, unsigned char *p_data, unsigned int datalen, unsigned int timeout_ms)
{
    fd_set         read_fds;
    FD_ZERO(&read_fds);
    FD_SET(fd, &read_fds);

    struct timeval tv;
    tv.tv_sec  = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;

    int ret = select(fd + 1, &read_fds, NULL, NULL, timeout_ms == 0 ? NULL : &tv);

    /* Zero fds ready means we timed out */
    if (ret == 0) {
        hal_log_info("select timeout!");
        return 0; /* receive timeout */
    }

    if (ret < 0) {
        if (errno == EINTR) {
            hal_log_info("select EINTR be caught");
            return 0; /* want read */
        }

        hal_log_err("select-read error: %s", strerror(errno));
        return -1; /* receive failed */
    }

    /* This call will not block */
    return HAL_UDP_Read(fd, p_data, datalen);
}


int HAL_UDP_CreateBind(const char *host, unsigned short port)
{
    int             ret;
    struct addrinfo hints, *addr_list, *cur;
    int             fd = 0;

    char port_str[6] = {0};
    snprintf(port_str, 6, "%d", port);

    memset((char *)&hints, 0x00, sizeof(hints));
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_family   = AF_INET;
    hints.ai_protocol = IPPROTO_UDP;

    hal_log_debug("establish udp connection with server(host=%s port=%s)", host, port_str);

    if (getaddrinfo(host, port_str, &hints, &addr_list) != 0) {
        hal_log_err("getaddrinfo error,errno:%s", strerror(errno));
        return -1;
    }

    for (cur = addr_list; cur != NULL; cur = cur->ai_next) {
        fd = socket(cur->ai_family, cur->ai_socktype, cur->ai_protocol);
        if (fd < 0) {
            ret = -1;
            continue;
        }

        int iOptval = 1;
        if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &iOptval, sizeof(int)) < 0) {
            hal_log_err("setsockopt SO_REUSEADDR failed", strerror(errno));
        }
        if (setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &iOptval, sizeof(int)) < 0) {
            hal_log_err("setsockopt SO_BROADCAST failed", strerror(errno));
        }

        hal_log_debug("establish udp connection with server(host=%d port=%d)", ((struct sockaddr_in *)cur->ai_addr)->sin_addr,
              ((struct sockaddr_in *)cur->ai_addr)->sin_port);

        if (0 == bind(fd, cur->ai_addr, cur->ai_addrlen)) {
            ret = fd;
            break;
        }

        close(fd);
        ret = -1;
    }

    if (ret < 0) {
        hal_log_err("fail to establish udp");
    } else {
        hal_log_info("success to establish udp, fd=%d", ret);
    }

    freeaddrinfo(addr_list);

    hal_log_info("HAL_UDP_Connect fd:%d", ret);

    return ret;
}

int HAL_UDP_ReadTimeoutPeerInfo(int fd, unsigned char *p_data, unsigned int datalen, unsigned int timeout_ms,
                                char *recv_ip_addr, unsigned char recv_addr_len, unsigned short *recv_port)
{
    int                ret;
    struct timeval     tv;
    fd_set             read_fds;
    struct sockaddr_in source_addr;
    unsigned int       addrLen = sizeof(source_addr);
    int                len     = 0;

    FD_ZERO(&read_fds);
    FD_SET(fd, &read_fds);

    tv.tv_sec  = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;

    ret = select(fd + 1, &read_fds, NULL, NULL, timeout_ms == 0 ? NULL : &tv);

    if (ret == 0) {
        hal_log_info("select timeout!");
        return 0; /* receive timeout */
    }

    if (ret < 0) {
        if (errno == EINTR) {
            hal_log_info("select EINTR be caught");
            return 0; /* want read */
        }

        hal_log_err("select-read error: %s", strerror(errno));
        return -1; /* receive failed */
    }

    /* This call will not block */
    len = recvfrom(fd, p_data, datalen, MSG_DONTWAIT, (struct sockaddr *)&source_addr, &addrLen);

    char *ip = inet_ntoa(((struct sockaddr_in *)&source_addr)->sin_addr.s_addr);
    strcpy(recv_ip_addr, ip);
    *recv_port = ntohs(source_addr.sin_port);

    return len;
}

int HAL_UDP_WriteTo(int fd, const unsigned char *p_data, unsigned int datalen, char *host, unsigned short port)
{
    int             rc = -1;
    struct addrinfo hints, *addr_list;
    char            port_str[6] = {0};

    snprintf(port_str, 6, "%d", port);

    memset((char *)&hints, 0x00, sizeof(hints));
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_family   = AF_INET;
    hints.ai_protocol = IPPROTO_UDP;

    if ((rc = getaddrinfo(host, port_str, &hints, &addr_list)) != 0) {
        hal_log_err("getaddrinfo error,errno:%s, rc:%d", strerror(errno), rc);
        return -1;
    }

    hal_log_debug("(host=%d port=%d)", ((struct sockaddr_in *)addr_list->ai_addr)->sin_addr,
            ((struct sockaddr_in *)addr_list->ai_addr)->sin_port);

    rc = sendto(fd, p_data, datalen, 0, addr_list->ai_addr, addr_list->ai_addrlen);

    freeaddrinfo(addr_list);

    return rc;
}

void HAL_UDP_Close(int fd)
{
    close(fd);
}

#ifdef RT_USING_FINSH
#include "rt_shell.h"
#include "utlist.h"

typedef struct udp_ctx {
    struct udp_ctx *next;
    int fd;
    int server;
} udp_ctx_t;

static udp_ctx_t *_udp_ctx_list = NULL;

int cmd_udp(int argn, char **argv)
{
    if (argn < 2) {
        hal_log_info("usage: %s [op]\n    connect\n    close\n    send\n    recv\n    bind\n    dump", argv[0]);
        return 0;
    }

    const char *op = argv[1];
    if (!strcmp(op, "connect")) {
        if (argn < 4) {
            hal_log_info("usage: %s connect host port", argv[0]);
            return 0;
        }
        const char *host = argv[2];
        int port = atoi(argv[3]);
        int fd = HAL_UDP_Connect(host, port);
        if (fd >= 0) {
            udp_ctx_t *ctx = calloc(1, sizeof(udp_ctx_t));
            ctx->fd = fd;
            LL_APPEND(_udp_ctx_list, ctx);
            hal_log_info("connect success, fd = %d", fd);
        }
    } else if (!strcmp(op, "close")) {
        if (argn < 3) {
            hal_log_info("usage: %s close fd", argv[0]);
            return 0;
        }
        int fd = atoi(argv[2]);
        udp_ctx_t *el;
        LL_FOREACH(_udp_ctx_list, el)
            if (el->fd == fd)
                break;

        if (el) {
            hal_log_info("socket %d close", fd);
            HAL_UDP_Close(fd);
            LL_DELETE(_udp_ctx_list, el);
            free(el);
        } else {
            hal_log_warn("not find socket %d", fd);
        }
    } else if (!strcmp(op, "recv")) {
        if (argn < 3) {
            hal_log_info("usage: %s recv fd", argv[0]);
            return 0;
        }
        int fd = atoi(argv[2]);
        udp_ctx_t *el;
        LL_FOREACH(_udp_ctx_list, el)
            if (el->fd == fd)
                break;

        if (el) {
            while (1) {
                char buf[1024];
                char ip_addr[32];
                uint16_t port;
                int ret;
                if (el->server) {
                    ret = HAL_UDP_ReadTimeoutPeerInfo(fd, (uint8_t *)buf, sizeof(buf), 100, ip_addr, sizeof(ip_addr), &port);
                } else {
                    ret = HAL_UDP_ReadTimeout(fd, (uint8_t *)buf, sizeof(buf), 100);
                }
                if (ret > 0) {
                    if (el->server) {
                        hal_log_info("udp server fd[%d], recv from [%s:%d], len(%d):", fd, ip_addr, port, ret);
                    } else {
                        hal_log_info("udp client fd[%d], recv len(%d):", fd, ret);
                    }
                    hal_log_printf_hex(HAL_LOG_LEVEL_INFO, buf, ret);
                } else {
                    hal_log_info("udp socket fd[%d], recv err, ret = %d", fd, ret);
                    break;
                }
            }
        } else {
            hal_log_warn("not find socket %d", fd);
        }
    } else if (!strcmp(op, "send")) {
        if (argn < 4) {
            hal_log_info("usage: %s send fd xxxstr_infoxxx host port", argv[0]);
            return 0;
        }
        int fd = atoi(argv[2]);
        udp_ctx_t *el;
        LL_FOREACH(_udp_ctx_list, el)
            if (el->fd == fd)
                break;
        if (el) {
            const char *dat = argv[3];
            int ret;
            if (el->server) {
                const char *host = "255.255.255.255";
                uint16_t port = 777;
                if (argn >= 5)
                    host = argv[4];
                if (argn >= 6)
                    port = atoi(argv[5]);
                ret = HAL_UDP_WriteTo(fd, (const uint8_t *)dat, strlen(dat), host, port);
            } else {
                ret = HAL_UDP_Write(fd, (const uint8_t *)dat, strlen(dat));
                hal_log_info("udp fd[%d] send(%d): %s", fd, ret, dat);
            }
        } else {
            hal_log_warn("not find socket %d", fd);
        }
    } else if (!strcmp(op, "bind")) {
        const char *host = "localhost";
        uint16_t port = 777;
        if (argn >= 3)
            host = argv[2];
        if (argn >= 4)
            port = atoi(argv[3]);
        int fd = HAL_UDP_CreateBind(host, port);
        if (fd >= 0) {
            udp_ctx_t *ctx = calloc(1, sizeof(udp_ctx_t));
            ctx->fd = fd;
            ctx->server = 1;
            LL_APPEND(_udp_ctx_list, ctx);
            hal_log_info("udp create server success, fd = %d", fd);
        }
    } else if (!strcmp(op, "dump")) {
        hal_log_info("udp dump:");
        udp_ctx_t *el;
        LL_FOREACH(_udp_ctx_list, el) {
            struct sockaddr_in peer;
            socklen_t          sLen      = sizeof(peer);
            int                peer_port = 0;
            getpeername(el->fd, (struct sockaddr *)&peer, &sLen);
            peer_port = ntohs(peer.sin_port);
            printf("fd[%d]: peer addr [%s:%d], %s\n", el->fd, inet_ntoa(peer.sin_addr), peer_port, el->server? "server":"client");
        }
    } else {
        hal_log_warn("unkown op %s", op);
    }
    return 0;
}
MSH_CMD_EXPORT_ALIAS(cmd_udp, udp, udp cmd.);

void udp_shell_debug(void)
{
}

#endif
