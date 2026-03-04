#ifndef __GLOBAL_H__
#define __GLOBAL_H__

#ifdef __cplusplus
extern "C" {
#endif

typedef enum  {
    SYSTEM_STATUS_WAIT_UART_INFO,
    SYSTEM_STATUS_NOT_CONFIG,
    SYSTEM_STATUS_CONFIGED_NOT_WIFI,
    SYSTEM_STATUS_CONFIGED_WIFIED_AND_INIT,
    SYSTEM_STATUS_CONFIGED_WIFIED_NOT_CLOUD,
    SYSTEM_STATUS_CONFIGED_WIFIED_CLOUDED,
    SYSTEM_STATUS_BLE_REMOTE_BIND_SUCCESS,
    SYSTEM_STATUS_UNKNOW = 0xFF,
} system_status_t;

void global_init(void);

void *get_quick_evloop(void);
void *get_global_evloop(void);

const char *global_did_get(void);
int global_did_set(char *did);

const char *global_cert_token_get(void);
int global_cert_token_set(const char *token);
void global_free_token(void);

const char *global_botid_get(void);
int global_botid_set(char *botid);

const char *global_audio_config_str_get(void);
int global_audio_config_str_set(char *config);

const char *global_device_token_get(void);
int global_device_token_set(char *device_token);

void set_system_status(int status);
int get_system_status(void);

#ifdef __cplusplus
}
#endif




#endif