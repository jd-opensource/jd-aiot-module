#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_system.h"
#include "nvs_flash.h"
#include "esp_mac.h"
#include "esp_sntp.h"
#include "time.h"
#include "esp_littlefs.h"

#include "wifi_manager.h"
#include "nimble_app.h"
#include "nimble_client.h"

#include "evloop.h"
#include "hal_log.h"
#include "hal_err.h"
#include "hal_kv_db.h"
#include "xcp_client.h"

#include "dev_info.h"
#include "voice.h"
#include "uart_handler.h"
#include "event_definitions.h"
#include "cloud.h"
#include "global.h"
#include "protocol.h"
// #include "timestamp_calc.h"
#include "air_conditioner_timer.h"
#include "version.h"

// #define NET_CONFIG_TIMEOUT2         (100 * 60 * 1000)   // 100 min


static void *g_evloop = NULL;
static void *q_evloop = NULL;

void *get_global_evloop(void)
{
    return g_evloop;
}

void *get_quick_evloop(void)
{
    return q_evloop;
}

static esp_err_t fs_init(void)
{
    esp_vfs_littlefs_conf_t conf = {
        .base_path = "/data",
        .partition_label = "littlefs",
        .format_if_mount_failed = 1,
        .dont_mount = 0,
    };
    esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK) {
        hal_log_err("mount littlefs fail, err = %d", err);
    } else {
        hal_log_info("mount littlefs in /data success");
    }
    return err;
}

static void ble_config_cb(void *usr_data, const char *server_url, const char *cert_token, const char *ssid, const char *psk, const char *timestamp_str, void *raw_param);
static void ble_bind_cb(const uint8_t *mac_addr);


void nimble_app_restart(void)
{
    nimble_client_set_notify_callback(voice_notify_handler);
    nimble_client_bind_success_callback(ble_bind_cb);

    unsigned char mac[6];
    esp_err_t err = esp_read_mac(mac, ESP_MAC_BT);
    if (err != ESP_OK) {
        hal_log_err("esp_read_mac failed: %s", esp_err_to_name(err));
        return;
    }

    hal_log_info("module mac: %02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4],mac[5]);
    char dev_name[32];
    snprintf(dev_name, sizeof(dev_name), "JD.IoT.%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4],mac[5]);

    uint32_t pid = 0;
    uint16_t model_id = 0;
    if (get_info_by_key(KV_DEV_PID, (char *)&pid, sizeof(pid)) != HAL_OK) {
        hal_log_err("Get device pid in start ble configure.");
        return;
    }
    if (get_info_by_key(KV_DEV_MODEL_ID, (char *)&model_id, sizeof(model_id)) != HAL_OK ) {
        hal_log_warn("Get device model id error.");
        return;
    }    

    nimble_app_start(dev_name, global_did_get(), mac, pid, model_id);
}

void wifi_event_callback(wifi_mgr_event_t event, void *data)
{
    if (event == WIFI_MGR_EVENT_SCAN_DONE) {
        hal_log_info(">>> WIFI_MGR_EVENT_SCAN_DONE");
    } else if (event == WIFI_MGR_EVENT_GOT_IP) {
        hal_log_info(">>> WIFI_MGR_EVENT_GOT_IP");
        event_manager_post_event(SYSTEM_EVENT_WIFI_CONNECTED, NULL, 0, portMAX_DELAY);
    } else if (event == WIFI_MGR_EVENT_DISCONNECTED) {
        hal_log_info("WIFI_MGR_EVENT_DISCONNECTED");
        event_manager_post_event(SYSTEM_EVENT_WIFI_CONNECT_FAILED, NULL, 0, portMAX_DELAY);
    }
    return ;
}

static void ble_config_cb(void *usr_data, const char *server_url, const char *cert_token, const char *ssid, const char *psk, const char *timestamp_str, void *raw_param)
{
    if (server_url == NULL) {
        server_url = PUBLIC_CONFIG_REQUEST_DEFAULT_URL;
    }

    if (set_info_by_key(KV_CONFIG_REQUEST_URL, (char *)server_url, strlen(server_url)) != HAL_OK) {
        hal_log_err("save config request url error.");
        event_manager_post_event(SYSTEM_EVENT_REBOOT, NULL, 0, portMAX_DELAY);
        return;
    }

    if (cert_token != NULL) {
        int ret = global_cert_token_set(cert_token);
        if (ret != 0) {
            hal_log_err("save cert token: %s failed, ret = %d", cert_token, ret);
        }
    }

    if (timestamp_str != NULL) {
        uint64_t timestamp = strtoull(timestamp_str, NULL, 10);
        hal_log_info("timestamp: %llu",  timestamp);

        struct timeval tv = {
            .tv_sec = timestamp/1000,
            .tv_usec = (timestamp%1000)*1000,
        };

        if (settimeofday(&tv, NULL) != 0) {
            hal_log_warn("Failed to set the configure timestamp.");
            //return;
        }
    }

    if ((ssid != NULL) && (psk != NULL)) {
        if (wifi_manager_save_config(ssid, psk) != ESP_OK) {
            hal_log_err("save ssid/psk to nvs failed");
            wifi_manager_clear_config();
            event_manager_post_event(SYSTEM_EVENT_REBOOT, NULL, 0, portMAX_DELAY);
        }
    }

    event_manager_post_event(SYSTEM_EVENT_BLE_NETWORK_SUCCESS, NULL, 0, portMAX_DELAY);
}

static void ble_bind_cb(const uint8_t *mac_addr)
{
    ble_bind_info_t bind_info;
    memcpy(bind_info.mac, mac_addr, 6);
    bind_info.status = BLE_BIND_STATUS_TRUE;
    set_ble_bind_info(&bind_info);

    hal_log_info("remote ble bind success; mac addr: 0x%02x%02x%02x%02x%02x%02x", mac_addr[0], mac_addr[1], mac_addr[2], mac_addr[3], mac_addr[4], mac_addr[5]);
    protocol_request(PROTOCOL_CMD_NOTIFY_BLE_BIND_STATUS, bind_info.mac, sizeof(bind_info.mac), NULL);
}

#define UART_KEEPLIVE_TIME_SEC          (60)
static void uart_keeplive_cb(void *user_data)
{
    protocol_request(PROTOCOL_CMD_KEEPALIVE, NULL, 0, NULL);
}

#define GLOBAL_TIMER_SET_SEC            (10)
static void timer_callback(void *user_data)
{
    printf("free heap size: %ld, internal size: %ld, minimum size: %ld, firm version: %s\n",
            esp_get_free_heap_size(),
            esp_get_free_internal_heap_size(),
            esp_get_minimum_free_heap_size(),
            FIRM_VERSION);
    req_notify_all(GLOBAL_TIMER_SET_SEC);
}

void app_main(void)
{
    hal_kv_init();

    hal_log_set_level(HAL_LOG_LEVEL_INFO);
    // hal_log_set_level(HAL_LOG_LEVEL_DEBUG);
    hal_log_info("aircondition app version: %s", FIRM_VERSION);
    hal_log_info("firmware build time: %s %s", __DATE__, __TIME__);

    if (fs_init() != ESP_OK) {
        vTaskDelay(3000 / portTICK_PERIOD_MS);
        esp_restart();
    }

    uart_init();

    q_evloop = evloop_thread_create2("q_evloop", 1024 * 2, 6);
    g_evloop = evloop_thread_create2("g_evloop", 1024 * 4, 5);

    // 初始化全局配置
    global_init();

    ESP_ERROR_CHECK(event_manager_init());
    register_app_event_handlers();

    wifi_manager_init();
    wifi_manager_register_callback(wifi_event_callback);

    voice_process_handler();
    nimble_client_set_notify_callback(voice_notify_handler);
    nimble_client_bind_success_callback(ble_bind_cb);

    uart_handler();

    iot_cloud_init();

    audio_message_set();
   
    // nimble_app_set_cb(ble_config_cb, NULL);
    nimble_app_set_cb(ble_config_cb, NULL, 0);

    set_system_status(SYSTEM_STATUS_UNKNOW);

    esp_err_t err = ac_timer_init();
    if (err != ESP_OK) {
        hal_log_err("ac_timer_init failed");
    }

    evloop_timer_create(get_global_evloop(), UART_KEEPLIVE_TIME_SEC * 1000, 1, uart_keeplive_cb, NULL, NULL);

    event_manager_post_event(SYSTEM_EVENT_INFO_CHECK, NULL, 0, portMAX_DELAY);

    evloop_timer_create(get_global_evloop(), 10000, 1, timer_callback, NULL, NULL);
}
