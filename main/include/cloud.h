#ifndef __CLOUD_H__
#define __CLOUD_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "xcp_client.h"

void *cloud_start(xcp_connect_evt_cb_t connect_cb);
void cloud_stop(void *ctx);
void cloud_info_delete(void);


void cloud_set_url(const char *url);




#ifdef __cplusplus
}
#endif

#endif