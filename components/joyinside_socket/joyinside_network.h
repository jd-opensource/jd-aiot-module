#ifndef __JOYINSIDE_NETWORK_H__
#define __JOYINSIDE_NETWORK_H__

#include <stdint.h>
#include "joyinside_tls.h"

typedef enum {
    NETWORK_TCP = 0,
    NETWORK_TLS = 1,
    NETWORK_UDP = 2,
} NETWORK_TYPE;

typedef struct network network_t;

struct network {
    int (*connect)(network_t *pNetwork, const char *host, int port, uint32_t timeout_ms);
    void (*disconnect)(network_t *pNetwork);
    int (*write)(network_t *pNetwork, const uint8_t *buf, int len, uint32_t timeout_ms);
    int (*read)(network_t *pNetwork, uint8_t *buf, int len, uint32_t timeout_ms);
    NETWORK_TYPE type;
    int running;
};

network_t *joyinside_network_new(NETWORK_TYPE type);
void joyinside_network_delete(network_t *pNetwork);

int joyinside_network_read_len(network_t *pNetwork, uint8_t *buf, int len, uint32_t timeout_ms);

void joyinside_network_tls_set_params(network_t *pNetwork, tls_param_t *param);
void network_tls_free_params(network_t *pNetwork);

int network_fd(network_t *pNetwork);

#endif
