#ifndef __NIMBLE_APP_H__
#define __NIMBLE_APP_H__

#include <stdint.h>

typedef void (*nimble_app_cb_t)(void *usr_data, const char *server_url, const char *token, const char *ssid, const char *psk, const char *timestamp, void *raw_param);
// void nimble_app_set_cb(nimble_app_cb_t cb, void *usr_data);
void nimble_app_set_cb(nimble_app_cb_t cb, void *user_data, int always_run);

void nimble_app_start(const char *name, const char *did, const uint8_t *mac, uint32_t pid, uint16_t model_id);
void nimble_app_stop(void);

void nimble_adv_start(void);

void nimble_adv_stop(void);

#endif
