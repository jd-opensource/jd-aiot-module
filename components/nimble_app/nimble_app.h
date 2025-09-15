#ifndef __NIMBLE_APP_H__
#define __NIMBLE_APP_H__

#include <stdint.h>

typedef void (*nimble_app_cb_t)(void *usr_data, const char *url, const char *ssid, const char *psk, void *raw_param);
void nimble_app_set_cb(nimble_app_cb_t cb, void *usr_data);

void nimble_app_start(const char *name, const uint8_t *psk, const char *did, const uint8_t *mac, uint32_t pid);
void nimble_app_stop(void);

#endif
