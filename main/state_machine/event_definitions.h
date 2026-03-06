#ifndef __EVENT_DEFFINITIONS_H__
#define __EVENT_DEFFINITIONS_H__

#include "esp_event.h"

ESP_EVENT_DECLARE_BASE(APP_EVENTS);

typedef enum {
    APP_EVENT_RECV_WIFI_CONFIG_SUCCEED,
    APP_EVENT_RECV_WIFI_CONFIG_FAILED,
    APP_EVENT_TIME_INIT_SUCCEED,
    APP_EVENT_PUBLIC_CONFIG_POST_SUCCEED,
    APP_EVENT_PUBLIC_CONFIG_POST_FAILED,
    APP_EVENT_CERT_POST_SUCCEED,
    APP_EVENT_CERT_POST_FAILED,
    APP_EVENT_XIOT_CONNECT_SUCCEED,
    APP_EVENT_XIOT_CONNECT_FAILED,
    APP_EVENT_DEVICE_TOKEN_SUCCEED,
    APP_EVENT_DEVICE_TOKEN_FAILED,
    APP_EVENT_BOTID_POST_SUCCEED,
    APP_EVENT_BOTID_POST_FAILED,
    APP_EVENT_MAX
} app_event_id_t;

typedef enum {
    APP_BLE_STATUS_NETWORK_SUCCESS = 0x0000,
    APP_BLE_STATUS_WIFI_CONNECTING = 0x0001,
    APP_BLE_STATUS_WIFI_CONNECT_FAILED = 0x8001,
    APP_BLE_STATUS_CERT_GETING = 0x0002,
    APP_BLE_STATUS_CERT_GET_FAILED = 0x8002,
    APP_BLE_STATUS_XIOT_CONNECTING = 0x0003,
    APP_BLE_STATUS_XIOT_CONNECT_FAILED = 0x8003,
    // ...
    APP_BLE_STATUS_UNDEFINE = 0xFFFE,
    APP_BLE_STATUS_UNRECVIVE_CONFIG = 0xFFFF
} app_wifi_status_code_t;

typedef enum {
    SYSTEM_EVENT_INFO_CHECK = 1,
    SYSTEM_EVENT_START_WIFI_CONNECT,
    SYSTEM_EVENT_WIFI_CONNECTING,
    SYSTEM_EVENT_WIFI_CONNECTED,
    SYSTEM_EVENT_WIFI_CONNECT_FAILED,
    SYSTEM_EVENT_STOP_WIFI,
    SYSTEM_EVENT_BLE_INIT,
    SYSTEM_EVENT_START_BLE_PROV,
    SYSTEM_EVENT_STOP_BLE_PROV,
    SYSTEM_EVENT_BLE_NETWORK_SUCCESS,
    SYSTEM_EVENT_BLE_NETWORK_TIMEOUT,
    SYSTEM_EVENT_PREPARE_INIT,
    SYSTEM_EVENT_NTP_SYNC_SUCCESS,
    SYSTEM_EVENT_CONNECT_CLOUD,
    SYSTEM_EVENT_XIOT_CLOUD_CONNECTED,
    SYSTEM_EVENT_XIOT_CLOUD_DISCONNECTED,

    SYSTEM_EVENT_REBOOT,
    SYSTEM_EVENT_RESET,
    SYSTEM_EVENT_MAX
} system_event_id_t;


typedef struct {
    int data_length;
    void *data;
} app_event_data_t;


esp_err_t event_manager_init(void);

esp_err_t event_manager_register_handler(esp_event_base_t event_base, int32_t event_id, esp_event_handler_t event_handler, void *event_handler_arg);

esp_err_t event_manager_post_event(int32_t event_id, void *event_data, size_t event_data_size, TickType_t ticks_to_wait);

esp_event_loop_handle_t event_manager_get_loop(void);

void event_manager_deinit(void);

void register_app_event_handlers(void);

#endif