#ifndef __OTA_H__
#define __OTA_H__

enum {
    OTA_STATE_INIT = 0,
    OTA_STATE_IN_PROGRESS,
    OTA_STATE_SUCCESS,
    OTA_STATE_FAIL,
};

#define OTA_MD5_STRING_LEN      32

typedef void (*ota_cb_t)(void *usr_data, int ota_state, int percent);
void ota_start(const char *url, ota_cb_t cb, char *md5, void *usr_data);
void nimble_app_restart(void);
#endif
