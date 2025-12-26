#ifndef __CLOUD_H__
#define __CLOUD_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "xcp_client.h"

int joyinside_iot_cloud_start();

void joyinside_iot_cloud_disconnect();

int joyinside_iot_cloud_init();

void joyinside_iot_cloud_deinit();

void *get_xcp_client_ctx();

int joyinside_iot_request_config();

int joyinside_iot_cloud_is_connected();

#ifdef __cplusplus
}
#endif

#endif