#ifndef __OTA_H__
#define __OTA_H__

enum {
    OTA_STATE_INIT = 0,
    OTA_STATE_IN_PROGRESS,
    OTA_STATE_SUCCESS,
    OTA_STATE_FAIL,
};

enum {
    OTA_STATE_RESULT_SUCCESS = 0,
    OTA_STATE_RESULT_DOWNLOAD_FAILED,
    OTA_STATE_RESULT_VERFICATION_FAILED,
    OTA_STATE_RESULT_UPDATE_FAILED,
    OTA_STATE_RESULT_WRONG_DID,
    OTA_STATE_RESULT_WRITE_FLASH_FAILED,
    OTA_STATE_RESULT_VERSOIN_VERFICATION_FAILED,
    OTA_STATE_RESULT_DUPLICATE_KEY = 16,
    OTA_STATE_RESULT_RECORD_TIMEOUT,
    OTA_STATE_RESULT_INVAILD_PARAMS = 241,
};

#define OTA_MD5_STRING_LEN      32

typedef void (*ota_cb_t)(void *usr_data, int ota_state, int result, int percent);
void ota_start(const char *url, ota_cb_t cb, char *md5, void *usr_data);
void nimble_app_restart(void);
#endif
