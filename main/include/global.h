#ifndef __GLOBAL_H__
#define __GLOBAL_H__

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include <ctype.h>


void *get_quick_evloop(void);
void *get_global_evloop(void);

void *get_xcp_client_ctx(void);


void global_config_init();

char *get_did();

char *get_uid();

char *get_botid();

typedef enum {
    WIFI_TIMEOUT_CLOSE_LED = 0,
    WIFI_CONNECT_NORMAL_ALWAYS_ON = 1,
    WIFI_DISCONNECT_LED_BLINK = 2,
    WIFI_STATUS_MAX
} wifi_connect_status_t;

void wifi_set_connect_status(int status);
int wifi_get_connect_status(void);


int wifi_reset(void);


#ifdef __cplusplus
}
#endif




#endif