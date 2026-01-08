#ifndef __GLOBAL_H__
#define __GLOBAL_H__

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>
#include <ctype.h>
#include "dev_info.h"


void *get_quick_evloop(void);
void *get_global_evloop(void);


void *get_xcp_client_ctx(void);


int global_config_init(void);
void global_config_deinit(void);


char *global_cert_token_get(void);
char *global_botid_get(void);
char *global_did_get(void);
char *global_dev_cert_get(void);
char *global_private_key_get(void);
char *global_server_url_get(void);


int global_cert_token_set(const char *token);
int global_botid_set(const char *botid);
int global_did_set(const char *did);
int global_dev_cert_set(const char *dev_cert);
int global_private_key_set(const char *priv_key);
int global_server_url_set(const char *server_url);

char *global_device_token_get(void);
int global_device_token_set(const char *token);

char *global_ai_config_get(void);
int global_ai_config_set(const char *ai_config);

typedef enum {
    WIFI_TIMEOUT_CLOSE_LED = 0,
    WIFI_CONNECT_NORMAL_ALWAYS_ON = 1,
    WIFI_DISCONNECT_LED_BLINK = 2,
    WIFI_STATUS_MAX
} wifi_connect_status_t;

void wifi_set_connect_status(int status);
int wifi_get_connect_status(void);
int wifi_reset(void);

void set_ac_idu_type(uint8_t type);
uint8_t get_ac_idu_type(void);


char *get_ac_device_type(void);
uint32_t get_ac_pid(void);

#ifdef __cplusplus
}
#endif




#endif