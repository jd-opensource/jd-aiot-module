#ifndef __DEV_INFO_H__
#define __DEV_INFO_H__


#define DEV_PRODUCT_ID      4895308
#define FIRM_VERSION        "0.0.1"

#define DEV_DID							"AC1367"

#define WIFI_SSID      "smallxing"
#define WIFI_PASSWORD  "zhaoxing123"

#define ACCESS_KEY_GET_ID       "5013"
#define ACCESS_KEY_SET_ID       "5014"

#define DOMAIN_URL_MAX_LEN      128
#define XIOT_ADDRESS_MAX_LEN    1024

// NTP服务器配置
#define NTP_SERVER1    "pool.ntp.org"
#define NTP_SERVER2    "ntp4.aliyun.com"
#define NTP_SYNC_TIMEOUT_MS 10000  // 10秒超时

#define KV_CLOUND_BIND      "kv_cloud_bind"

#define KV_BLE_BIND         "kv_ble_bind"
#define KV_BIND             "bind"
#define KV_SSID             "ssid"
#define KV_PSK              "passwd"
#define KV_ACCESSKEY        "accesskey"

// #define KV_ENV              "env"
#define KV_SERVER_URL       "server_url"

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

int device_server_url_info_set(const char *url);
int device_server_url_info_get(char url[XIOT_ADDRESS_MAX_LEN]);

int device_accesskey_info_set(const char *accesskey);
int device_accesskey_info_get(char accesskay[129]);

#endif