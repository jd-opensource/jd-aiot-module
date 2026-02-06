#include <stdlib.h>

#include "joyinside_network.h"
#include "joyinside_tcp.h"
#include "joyinside_tls.h"
#include "joyinside_udp.h"

#include "joyinside_log.h"

//tcp
typedef struct {
    network_t par;
    int fd;
} network_tcp_t;

static int network_tcp_connect(network_t *pNetwork, const char *host, int port, uint32_t timeout_ms)
{
    network_tcp_t *p = (network_tcp_t *)pNetwork;
    p->fd = joyinside_tcp_connect(host, port, timeout_ms);
    if (p->fd < 0) {
        return -1;
    }
    return 0;
}

static int network_tcp_read(network_t *pNetwork, uint8_t *buf, int len, uint32_t timeout_ms)
{
    network_tcp_t *p = (network_tcp_t *) pNetwork;
    return joyinside_tcp_read(p->fd, buf, len, timeout_ms);
}

static int network_tcp_write(network_t *pNetwork, const uint8_t *buf, int len, uint32_t timeout_ms)
{
    network_tcp_t *p = (network_tcp_t *) pNetwork;
    return joyinside_tcp_write(p->fd, buf, len, timeout_ms);
}

static void network_tcp_disconnect(network_t *pNetwork)
{
    network_tcp_t *p = (network_tcp_t *) pNetwork;
    if (p->fd >= 0) {
        joyinside_tcp_disconnect(p->fd);
        p->fd = -1;
    }
}

// udp
typedef struct {
    network_t par;
    int fd;
} network_udp_t;

static int network_udp_connect(network_t *pNetwork, const char *host, int port, uint32_t timeout_ms)
{
    network_udp_t *p = (network_udp_t *)pNetwork;
    p->fd = joyinside_udp_connect(host, port);
    if (p->fd < 0) {
        return -1;
    }
    return 0;
}

static int network_udp_read(network_t *pNetwork, uint8_t *buf, int len, uint32_t timeout_ms)
{
    network_udp_t *p = (network_udp_t *) pNetwork;
    return joyinside_udp_read_timeout(p->fd, buf, len, timeout_ms);
}

static int network_udp_write(network_t *pNetwork, const uint8_t *buf, int len, uint32_t timeout_ms)
{
    network_udp_t *p = (network_udp_t *) pNetwork;
    return joyinside_udp_write(p->fd, buf, len);
}

static void network_udp_disconnect(network_t *pNetwork)
{
    network_udp_t *p = (network_udp_t *) pNetwork;
    joyinside_udp_disconnect(p->fd);
    p->fd = -1;
}


// tls
typedef struct {
    network_t par;
    void *ctx;
    tls_param_t *params;
} network_tls_t;

static int _network_tls_connect(network_t *pNetwork, const char *host, int port, uint32_t timeout_ms)
{
    network_tls_t *p = (network_tls_t *)pNetwork;
    p->ctx = joyinside_tls_connect(p->params, host, port, timeout_ms);
    if (p->ctx == NULL) {
        return -1;
    }
    return 0;
}

static int _network_tls_read(network_t *pNetwork, uint8_t *buf, int len, uint32_t timeout_ms)
{
    network_tls_t *p = (network_tls_t *)pNetwork;
    return joyinside_tls_read(p->ctx, buf, len, timeout_ms);
}

static int _network_tls_write(network_t *pNetwork, const uint8_t *buf, int len, uint32_t timeout_ms)
{
    network_tls_t *p = (network_tls_t *)pNetwork;
    return joyinside_tls_write(p->ctx, buf, len, timeout_ms);
}

static void _network_tls_disconnect(network_t *pNetwork)
{
    pNetwork->running = 0;

    network_tls_t *p = (network_tls_t *)pNetwork;
    if (p->ctx) {
        joyinside_tls_disconnect(p->ctx);
        p->ctx = NULL;
    }
}

network_t *joyinside_network_new(NETWORK_TYPE type)
{
    switch (type) {

    case NETWORK_TCP: {
        network_tcp_t *p       = (network_tcp_t *)calloc(1, sizeof(network_tcp_t));
		if(!p)
		{
			joyinside_log_err("malloc p fail\r\n");
			return NULL;
		}		
        network_t *pNetwork    = (network_t *)p;
        pNetwork->type = type;
        pNetwork->running = 1;
        pNetwork->connect      = network_tcp_connect;
        pNetwork->read         = network_tcp_read;
        pNetwork->write        = network_tcp_write;
        pNetwork->disconnect   = network_tcp_disconnect;
        p->fd                  = -1;
        return pNetwork;
    }

    case NETWORK_TLS: {
        network_tls_t *p       = (network_tls_t *)calloc(1, sizeof(network_tls_t));
		if(!p)
		{
			joyinside_log_err("malloc p fail\r\n");
			return NULL;
		}		
        network_t *pNetwork    = (network_t *)p;
        pNetwork->type = type;
        pNetwork->running = 1;
        pNetwork->connect      = _network_tls_connect;
        pNetwork->read         = _network_tls_read;
        pNetwork->write        = _network_tls_write;
        pNetwork->disconnect   = _network_tls_disconnect;
        return pNetwork;
    }

    case NETWORK_UDP: {
        network_udp_t *p       = (network_udp_t *)calloc(1, sizeof(network_udp_t));
		if(!p)
		{
			joyinside_log_err("malloc p fail\r\n");
			return NULL;
		}			
        network_t *pNetwork    = (network_t *)p;
        pNetwork->type = type;
        pNetwork->running = 1;
        pNetwork->connect      = network_udp_connect;
        pNetwork->read         = network_udp_read;
        pNetwork->write        = network_udp_write;
        pNetwork->disconnect   = network_udp_disconnect;
        p->fd                  = -1;
        return pNetwork;
    }

    default:
        break;
    }

    return NULL;
}

void joyinside_network_delete(network_t *pNetwork)
{
    if (!pNetwork)
        return;

    pNetwork->running = 0;    
    if (pNetwork->type == NETWORK_TLS) {
        network_tls_free_params(pNetwork);
    }

    free(pNetwork);
}

int joyinside_network_read_len(network_t *pNetwork, uint8_t *buf, int len, uint32_t timeout_ms)
{
    int ret;
    int recv_len = 0;

    do {
        ret = pNetwork->read(pNetwork, buf + recv_len, len - recv_len, timeout_ms);
    } while (ret > 0 && (recv_len += ret) < len && pNetwork->running);

    if (ret < 0) {
        return ret;
    }

    return recv_len;
}

void joyinside_network_tls_set_params(network_t *pNetwork, tls_param_t *param)
{
    network_tls_t *p = (network_tls_t *)pNetwork;
    p->params = param;
}

void network_tls_free_params(network_t *pNetwork)
{
    if (!pNetwork) {
        return;
    }
    network_tls_t *p = (network_tls_t *)pNetwork;
    if (p->params) {
        free(p->params);
        p->params = NULL;
    }    
}

int network_fd(network_t *pNetwork)
{
    switch (pNetwork->type)
    {
        case NETWORK_TCP:
            network_tcp_t *p1 = (network_tcp_t *)pNetwork;
            return p1->fd;
        case NETWORK_TLS:
            network_tls_t *p2 = (network_tls_t *)pNetwork;
            return joyinside_tls_fd(p2->ctx);
        case NETWORK_UDP:
            network_udp_t *p3 = (network_udp_t *)pNetwork;
            return p3->fd;
    }
    return -1;
}
