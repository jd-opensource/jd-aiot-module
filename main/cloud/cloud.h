#ifndef __CLOUD_H__
#define __CLOUD_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "xcp_client.h"


void *cloud_start(xcp_connect_evt_cb_t connect_cb, const char *url, const char *did, const char *dev_crt, const char *dev_key);
void cloud_stop(void *ctx);


// void cloud_set_url(const char *url);
// void system_factory(void);

void *get_xcp_client_ctx(void);

#ifdef __cplusplus
}
#endif

#endif