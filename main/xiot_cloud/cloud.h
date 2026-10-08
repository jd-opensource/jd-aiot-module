#ifndef __CLOUD_H__
#define __CLOUD_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "xcp_client.h"

#define XIOT_CLOUD_MSG_ID_STRING_SIZE       (21)

int cloud_start(xcp_connect_evt_cb_t connect_cb);
void cloud_disconnect(void);
void cloud_info_delete(void);

void *get_xcp_client_ctx(void);

void system_factory(void);

int iot_cloud_is_connected(void);

void device_info_notify(void *ctx);
void device_timer_notify(void *ctx);
void device_wifi_info_notify(void *ctx); 

void timer_prop_notify_set(int piid, xiot_prop_val_t *val);

void device_timer_write(const char *id, int siid, int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);
void timer_prop_read(const char *id, int siid, int piid, xiot_prop_result_t *result);

int iot_cloud_init(void);

int iot_cloud_deinit(void);

// void first_req_notfy_all_check(int sec);
void reset_req_notify_all_timeout(int32_t timeout_ms);
void req_notify_all(int sec);

void cloud_ota_state_report(void *usr_dat, int ota_state, int result, int percent);

#ifdef __cplusplus
}
#endif

#endif