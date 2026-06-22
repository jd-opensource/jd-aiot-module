#ifndef __CLOUD_H__
#define __CLOUD_H__

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>

#include "xcp_client.h"

#define XIOT_CLOUD_MSG_ID_STRING_SIZE       (21)

int joyinside_iot_cloud_start();

void joyinside_iot_cloud_disconnect();

int joyinside_iot_cloud_init();

void joyinside_iot_cloud_deinit();

void *get_xcp_client_ctx();

int joyinside_iot_cloud_is_connected();

void first_req_notfy_all_check(int sec);
void reset_req_notify_all_timeout(int32_t timeout_ms, bool first);
void req_notify_all(int sec);

void device_timer_write(const char *id, int siid, int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);
void timer_prop_read(const char *id, int siid, int piid, xiot_prop_result_t *result);

void device_timer_notify(void *ctx); 

void module_propites_notify(void *ctx);

void timer_prop_notify_set(int piid, xiot_prop_val_t *val);

#ifdef __cplusplus
}
#endif

#endif