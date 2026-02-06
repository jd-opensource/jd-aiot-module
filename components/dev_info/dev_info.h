#ifndef __DEV_INFO_H__
#define __DEV_INFO_H__

#include <stdint.h>

#define DOMAIN_URL_MAX_LEN      128
#define XIOT_ADDRESS_MAX_LEN    1024

#define KV_BLE_BIND             "kv_ble_bind"
#define KV_BIND                 "bind"
#define KV_SSID                 "ssid"
#define KV_PSK                  "passwd"

#define KV_DEV_DID              "did"
#define KV_DEV_CERT             "cert"
#define KV_DEV_PRIVATE_KEY      "private_key"

#define KV_DEV_APPID            "appid"
#define KV_VENDORID             "vendorid"
#define KV_ACCESSKEY_ID         "accesskeyID"
#define KV_ACCESSKEY_SECERT     "accesskeysecert"


#define KV_DEV_PID              "pid"
#define KV_DEV_MODEL_ID         "model_id"
#define KV_DEV_FEATURE_VERSION  "feature_ver"
#define KV_SERVER_URL           "server_url"
#define KV_ACCESS_POINT_URL     "access_url"

#define KV_BOTID                "botid"

#define KV_CONFIG_REQUEST_URL   "config_req_url"

#define KV_AI_BOTID_URL         "ai_botid_url"
#define KV_AI_CONFIG_STR        "ai_config_str"

#define KV_DEVICE_TOKEN         "device_token"

#define KV_TIMER_CONFIG         "timer_blob"

#define PUBLIC_CONFIG_REQUEST_DEFAULT_URL   "https://api.m.jd.com/api?functionId=V1_xiot_getPublicConfig&appid=jdsmart-device-iot"

#define KV_MCU_OTA_PARAMS       "fw_ota"

typedef enum {
    BLE_BIND_STATUS_FALSE = 0,
    BLE_BIND_STATUS_TRUE,
    BLE_BIND_STATUS_MAX
} ble_bind_status_t;

typedef struct {
    ble_bind_status_t status;
    uint8_t mac[6];
} ble_bind_info_t;

int aciga_str_to_hex(const char *src, uint8_t *dst, int len);

int set_bind_user(const char *user);
int get_bind_user(char buf[256]);

int set_ble_bind_info(const ble_bind_info_t *bind_info);
int get_ble_bind_info(ble_bind_info_t *bind_info);

int set_config_request_url(const char *config_request_url);
int get_config_request_url(char config_request_url[129]);

int set_info_by_key(char *key, char *buf, int len);
int get_info_by_key(char *key, char *buf, int len);




// info_status_t devinfo_check();



#endif