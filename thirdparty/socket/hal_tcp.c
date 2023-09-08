#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "hal_log.h"

#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/select.h>
#include <netdb.h>

#include <unistd.h>
#include <fcntl.h>

static int tcp_connect(int fd, const struct sockaddr *name, socklen_t namelen, uint32_t timeout_ms)
{
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, NULL) | O_NONBLOCK);

    if (0 == connect(fd, name, namelen)) {
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, NULL) & ~O_NONBLOCK);
        return 0;
    }

    if (errno != EINPROGRESS) {
        hal_log_err("sock[%d] connect error: %s", fd, strerror(errno));
        return -1;
    }

    fd_set write_sets;
    FD_ZERO(&write_sets);
    FD_SET(fd, &write_sets);

    fd_set err_sets;
    FD_ZERO(&err_sets);
    FD_SET(fd, &err_sets);

    struct timeval timeout;
    timeout.tv_sec  = timeout_ms / 1000;
    timeout.tv_usec = (timeout_ms % 1000) * 1000;

    int ret = select(fd + 1, NULL, &write_sets, &err_sets, &timeout);
    if (ret < 0) {
        hal_log_err("sock[%d] select error: %s", fd, strerror(errno));
        return -1;
    } else if (ret == 0) {
        hal_log_err("sock[%d] connect timeout", fd);
        return -1;
    } else {
        if (FD_ISSET(fd, &err_sets)) {
            int sockerr;
            socklen_t len = (socklen_t)sizeof(int);
            getsockopt(fd, SOL_SOCKET, SO_ERROR, (void*)(&sockerr), &len);
            hal_log_err("sock[%d] error: %s", fd, strerror(sockerr));
            return -1;
        } else {
            fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, NULL) & ~O_NONBLOCK);
            return 0;
        }
    }
}

int hal_tcp_connect(const char *host, uint16_t port, uint32_t timeout_ms)
{
    int             ret;
    struct addrinfo hints, *addr_list, *cur;
    int             fd = -1;

    char port_str[6];
    snprintf(port_str, 6, "%d", port);

    memset(&hints, 0x00, sizeof(hints));
    hints.ai_family   = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    ret = getaddrinfo(host, port_str, &hints, &addr_list);
    if (ret) {
        hal_log_err("getaddrinfo(%s:%s) error %d", host, port_str, ret);
        return -1;
    }

    ret = -1;
    for (cur = addr_list; cur != NULL; cur = cur->ai_next) {
        fd = socket(cur->ai_family, cur->ai_socktype, cur->ai_protocol);
        if (fd < 0) {
            continue;
        }

        if (tcp_connect(fd, cur->ai_addr, cur->ai_addrlen, timeout_ms) == 0) {
            ret = fd;
            break;
        }

        close(fd);
    }

    if (ret < 0) {
        hal_log_err("failed to connect with TCP server: %s:%s", host, port_str);
    } else {
        hal_log_info("connected with TCP server: %s:%s", host, port_str);
    }

    freeaddrinfo(addr_list);

    return ret;
}

int hal_tcp_disconnect(int fd)
{
    int rc;

#if 0
    /* Shutdown both send and receive operations. */
    rc = shutdown(fd, 2);
    if (0 != rc) {
        hal_log_err("shutdown error: %s", strerror(errno));
        return -1;
    }
#endif

    rc = close(fd);
    if (0 != rc) {
        hal_log_err("closesocket error: %s", strerror(errno));
        return -1;
    }

    return 0;
}

int hal_tcp_write(int fd, const unsigned char *buf, uint32_t len, uint32_t timeout_ms)
{
    fd_set write_sets;
    FD_ZERO(&write_sets);
    FD_SET(fd, &write_sets);

    fd_set err_sets;
    FD_ZERO(&err_sets);
    FD_SET(fd, &err_sets);

    struct timeval timeout;
    timeout.tv_sec  = timeout_ms / 1000;
    timeout.tv_usec = (timeout_ms % 1000) * 1000;

    int ret = select(fd + 1, NULL, &write_sets, &err_sets, &timeout);

    if (ret > 0) {
        if (FD_ISSET(fd, &err_sets)) {
            int sockerr;
            socklen_t len = (socklen_t)sizeof(int);
            getsockopt(fd, SOL_SOCKET, SO_ERROR, (void*)(&sockerr), &len);
            hal_log_err("sock[%d] error: %s", fd, strerror(sockerr));
            return -1;
        }
        return send(fd, buf, len, 0);
    } else if (0 == ret) {
        return 0;
    } else {
        if (EINTR != errno) {
            hal_log_err("sock[%d] select error: %s", fd, strerror(errno));
            return -1;
        } else {
            hal_log_info("select EINTR be caught");
            return 0;
        }
    }
}

int hal_tcp_read(int fd, unsigned char *buf, uint32_t len, uint32_t timeout_ms)
{
    fd_set read_sets;
    FD_ZERO(&read_sets);
    FD_SET(fd, &read_sets);

    fd_set err_sets;
    FD_ZERO(&err_sets);
    FD_SET(fd, &err_sets);

    struct timeval timeout;
    timeout.tv_sec  = timeout_ms / 1000;
    timeout.tv_usec = (timeout_ms % 1000) * 1000;

    int ret = select(fd + 1, &read_sets, NULL, &err_sets, &timeout);

    if (ret > 0) {
        if (FD_ISSET(fd, &err_sets)) {
            int sockerr;
            socklen_t len = (socklen_t)sizeof(int);
            getsockopt(fd, SOL_SOCKET, SO_ERROR, (void*)(&sockerr), &len);
            hal_log_err("sock[%d] error: %s", fd, strerror(sockerr));
            return -1;
        }
        return recv(fd, buf, len, 0);
    } else if (0 == ret) {
        return 0;
    } else {
        if (EINTR != errno) {
            hal_log_err("sock[%d] select error: %s", fd, strerror(errno));
            return -1;
        } else {
            hal_log_info("select EINTR be caught");
            return 0;
        }
    }
}

int hal_tcp_read_len(int fd, unsigned char *buf, uint32_t len, uint32_t timeout_ms)
{
    int len_recv = 0;
    do {
        int ret = hal_tcp_read(fd, buf + len_recv, len - len_recv, timeout_ms);
        if (ret < 0) {
            return ret;
        } else if (ret == 0) {
            break;
        } else {
            len_recv += ret;
        }
    } while (len_recv < len);

    return len_recv;
}


#ifdef RT_USING_FINSH
#include "rt_shell.h"
#include "utlist.h"

typedef struct tcp_ctx {
    struct tcp_ctx *next;
    int fd;
} tcp_ctx_t;

static tcp_ctx_t *_tcp_ctx_list = NULL;

int cmd_tcp(int argn, char **argv)
{
    if (argn < 2) {
        hal_log_info("usage: %s [op]\n    connect\n    close\n    write\n    read\n    dump", argv[0]);
        return 0;
    }

    const char *op = argv[1];
    if (!strcmp(op, "connect")) {
        if (argn < 4) {
            hal_log_info("usage: %s connect host port [timeout]", argv[0]);
            return 0;
        }
        const char *host = argv[2];
        int port = atoi(argv[3]);
        int timeout = 5000;
        if (argn >= 5)
            timeout = atoi(argv[4]);
        int fd = hal_tcp_connect(host, port, timeout);
        if (fd >= 0) {
            tcp_ctx_t *ctx = calloc(1, sizeof(tcp_ctx_t));
            ctx->fd = fd;
            LL_APPEND(_tcp_ctx_list, ctx);
            hal_log_info("connect success, fd = %d", fd);
        }
    } else if (!strcmp(op, "close")) {
        if (argn < 3) {
            hal_log_info("usage: %s close fd", argv[0]);
            return 0;
        }
        int fd = atoi(argv[2]);
        tcp_ctx_t *el;
        LL_FOREACH(_tcp_ctx_list, el)
            if (el->fd == fd)
                break;

        if (el) {
            hal_log_info("socket %d disconnect", fd);
            hal_tcp_disconnect(fd);
            LL_DELETE(_tcp_ctx_list, el);
            free(el);
        } else {
            hal_log_warn("not find socket %d", fd);
        }
    } else if (!strcmp(op, "read")) {
        if (argn < 3) {
            hal_log_info("usage: %s read fd", argv[0]);
            return 0;
        }
        int fd = atoi(argv[2]);
        tcp_ctx_t *el;
        LL_FOREACH(_tcp_ctx_list, el)
            if (el->fd == fd)
                break;

        if (el) {
            while (1) {
                char buf[256];
                int ret = hal_tcp_read(fd, (unsigned char *)buf, sizeof(buf), 50);
                if (ret >= 0) {
                    hal_log_info("tcp read len(%d):", ret);
                    if (ret == 0)
                        break;
                    hal_log_printf_hex(HAL_LOG_LEVEL_INFO, buf, ret);
                } else {
                    hal_log_err("tcp read err, close socket!");
                    hal_tcp_disconnect(fd);
                    LL_DELETE(_tcp_ctx_list, el);
                    free(el);
                    break;
                }
            }
        } else {
            hal_log_warn("not find socket %d", fd);
        }
    } else if (!strcmp(op, "write")) {
        if (argn < 4) {
            hal_log_info("usage: %s write fd xxxstr_infoxxx", argv[0]);
            return 0;
        }

        int fd = atoi(argv[2]);
        tcp_ctx_t *el;
        LL_FOREACH(_tcp_ctx_list, el)
            if (el->fd == fd)
                break;

        if (el) {
            const char *dat = argv[3];
            hal_log_info("tcp write data:%s", dat);
            int ret = hal_tcp_write(fd, (const unsigned char *)dat, strlen(dat), 50);
            if (ret >= 0) {
                hal_log_info("tcp write len(%d)", ret);
            } else {
                hal_log_err("tcp write err, close socket!");
                hal_tcp_disconnect(fd);
                LL_DELETE(_tcp_ctx_list, el);
                free(el);
            }
        } else {
            hal_log_warn("not find socket %d", fd);
        }
    } else if (!strcmp(op, "dump")) {
        hal_log_info("tcp dump:");
        tcp_ctx_t *el;
        LL_FOREACH(_tcp_ctx_list, el) {
            struct sockaddr_in peer;
            socklen_t          sLen      = sizeof(peer);
            int                peer_port = 0;
            getpeername(el->fd, (struct sockaddr *)&peer, &sLen);
            peer_port = ntohs(peer.sin_port);
            printf("fd[%d]: peer addr [%s:%d]\n", el->fd, inet_ntoa(peer.sin_addr), peer_port);
        }
    } else {
        hal_log_warn("unkown op %s", op);
    }
    return 0;
}
MSH_CMD_EXPORT_ALIAS(cmd_tcp, tcp, tcp cmd.);

void tcp_shell_debug(void)
{
}

#endif
