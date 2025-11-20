#ifndef __DEV_INFO_H__
#define __DEV_INFO_H__


#define DEV_PRODUCT_ID          4895308

#define FIRM_VERSION            "1.0.4"
#define OEM_ID                  "XF01"
#define HARDWARE_VERSION        "1.0.0"

#define CERT_NAMESPACE          "certificate"

#define DOMAIN_URL_MAX_LEN      128
#define XIOT_ADDRESS_MAX_LEN    1024

// NTP服务器配置
#define NTP_SERVER1             "pool.ntp.org"
#define NTP_SERVER2             "ntp4.aliyun.com"
#define NTP_SYNC_TIMEOUT_MS     10000  // 10秒超时


#define KV_BLE_BIND         "kv_ble_bind"
#define KV_BIND             "bind"
#define KV_SSID             "ssid"
#define KV_PSK              "passwd"
#define KV_ACCESSKEY        "accesskey"
#define KV_SERVER_URL       "server_url"

#define KV_DEVICE_TOKEN     "cert_token"
#define KV_BOTID            "botid"

#define KV_DEV_DID          "did"
#define KV_DEV_CERT         "cert"
#define KV_DEV_PRIVATE_KEY  "private_key"

#define KV_CONFIG_REQUEST_URL   "config_request_url"

#define KV_AI_CONFIG_STR        "ai_config_str"


#define PUBLIC_CONFIG_REQUEST_DEFAULT_URL   "https://api.m.jd.com/api?functionId=V1_xiot_getPublicConfig&appid=jdsmart-device-iot"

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

int device_accesskey_info_set(const char *accesskey);
int device_accesskey_info_get(char accesskay[129]);

int set_server_url(const char *server_url);
int get_server_url(char server_url[129]);

int set_device_token(const char *cert_token);
int get_device_token(char cert_token[129]);

int set_botid(const char *botid);
int get_botid(char botid[65]);


int set_dev_did(const char *did);
int get_dev_did(char did[25]);

int set_dev_cert(const char *cert);
int get_dev_cert(char cert[1025]);

int set_private_key(const char *private_key);
int get_private_key(char private_key[513]);

int set_config_request_url(const char *config_request_url);
int get_config_request_url(char config_request_url[129]);

int set_ai_voice_config_str(const char *ai_config);
int get_config_ai_voice_config_str(char ai_config[257]);

#endif