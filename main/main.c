#include <stdio.h>
#include "esp_system.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include "wifi_manager.h"
#include "websocket_client.h"
#include "app_events.h"
#include "ws_params.h"
#include "jd_voice_cmd.h"

#include "gatt_client.h"
#include "global_config.h"
#include "jd_voice.h"



static const char *TAG = "voice_ws";

// WiFi配置
#define WIFI_SSID      "smallxing"
#define WIFI_PASSWORD  "zhaoxing123"

// WebSocket服务器配置
#define WS_URI        "wss://joyinside.jd.com/soulmate/voiceCall/v4"
#define WS_SSL_ENABLE true

// NTP服务器配置
#define NTP_SERVER1    "pool.ntp.org"
#define NTP_SERVER2    "ntp4.aliyun.com"
#define NTP_SYNC_TIMEOUT_MS 10000  // 10秒超时

// 事件处理函数声明
static void wifi_event_handler(void* handler_args, esp_event_base_t base, 
                             int32_t id, void* event_data);
static void websocket_event_handler(void* handler_args, esp_event_base_t base, 
                                  int32_t id, void* event_data);
static void ble_event_handler(void* handler_args, esp_event_base_t base,
                            int32_t id, void* event_data);

// NTP时间同步回调函数
static void ntp_sync_callback(struct timeval *tv)
{
    time_t now;
    struct tm timeinfo;
    time(&now);
    localtime_r(&now, &timeinfo);

    char strftime_buf[64];
    strftime(strftime_buf, sizeof(strftime_buf), "%c", &timeinfo);
    ESP_LOGI(TAG, "NTP时间同步成功: %s", strftime_buf);

    esp_event_post(APP_EVENTS, APP_EVENT_NTP_SYNC_SUCCESS, NULL, 0, portMAX_DELAY);
}

// 初始化NTP时间同步
static void init_ntp(void)
{
    ESP_LOGI(TAG, "初始化NTP时间同步...");
    esp_event_post(APP_EVENTS, APP_EVENT_NTP_SYNC_START, NULL, 0, portMAX_DELAY);

    setenv("TZ", "CST-8", 1);
    tzset();
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(1, NTP_SERVER1);
    esp_sntp_setservername(0, NTP_SERVER2);
    esp_sntp_set_time_sync_notification_cb(ntp_sync_callback);
    esp_sntp_set_sync_mode(SNTP_SYNC_MODE_SMOOTH);
    esp_sntp_init();
}

static void ws_connect_start()
{
    websocket_client_config_t ws_config = {
        .uri = NULL,
        .ssl_enable = WS_SSL_ENABLE,
        .cert_pem = NULL,
        .use_global_ca_store = false,
        .skip_cert_verify = false,
        .auto_reconnect = true,
        .reconnect_timeout_ms = 10000,
        .network_timeout_ms = 10000
    };

    ws_auth_config ws_auth_conf = {
        .accessKeyID = "9bd7f169bb504ceab47abcbd",
        .accessKeySecret = "b180714bfac149c699ca8a3bc1d7324a",
        .version = "V2",
        .botid = get_botid()
    };

    char *uri_params = ws_generate_auth_params(&ws_auth_conf);
    if (!uri_params) {
        ESP_LOGE(TAG, "Generate WebSocket params error");
        return;
    }

    int uri_len = strlen(uri_params) + strlen(WS_URI) + 1;
    char *uri = (char *)malloc(uri_len);
    if (!uri) {
        ESP_LOGE(TAG, "OOM at alloc uri");
        free(uri_params);
        return;
    }

    memset(uri, 0x00, uri_len);    
    snprintf(uri, uri_len, "%s%s", WS_URI, uri_params);
    ESP_LOGI(TAG, "Websocket URI: %s", uri);
    ws_config.uri = uri;
    
    esp_err_t ret = websocket_client_init(&ws_config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "WebSocket客户端初始化失败: %s", esp_err_to_name(ret));
    }

    if (uri) {
        free(uri);
    }
    if (uri_params) {
        free(uri_params);
    }
}

void timer_callback() 
{
    printf("free heap size: %ld, internal size: %ld, minimum size: %ld\n",
            esp_get_free_heap_size(),
            esp_get_free_internal_heap_size(),
            esp_get_minimum_free_heap_size());
}

void app_main(void)
{
    // 初始化NVS
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_LOGI(TAG, "ESP32 启动成功");

    // 初始化全局配置
    global_config_init();

    // 创建默认事件循环
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    // 注册事件处理器
    ESP_ERROR_CHECK(esp_event_handler_register(APP_EVENTS, ESP_EVENT_ANY_ID, 
                                             wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(APP_EVENTS, ESP_EVENT_ANY_ID, 
                                             websocket_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(APP_EVENTS, ESP_EVENT_ANY_ID,
                                             ble_event_handler, NULL));

    esp_wifi_set_ps(WIFI_PS_NONE);
    // 配置并初始化WiFi
    wifi_manager_config_t wifi_config = {
        .ssid = WIFI_SSID,
        .password = WIFI_PASSWORD,
        .auto_reconnect = true,
        .reconnect_interval = 5000
    };

    ESP_LOGI(TAG, "正在初始化WiFi...");
    ret = wifi_manager_init(&wifi_config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "WiFi初始化失败: %s", esp_err_to_name(ret));
        return;
    }

    // 初始化BLE GATT
    ret = ble_gatt_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "BLE GATT初始化失败: %d", ret);
        return;
    }

    // 启动WiFi连接
    ret = wifi_manager_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "WiFi启动失败: %s", esp_err_to_name(ret));
        return;
    }

    // 启动BLE GATT任务
    ble_gatt_task();
    
    // uint8_t test_code[1600] = {0x00};
    // srand((uint8_t)time(NULL));
    // for (int i = 0; i < 1600; i++) {
    //     test_code[i] = (uint8_t)(rand() % 256);
    // }

    // audio_message_t * test_am = audio_message_create(2048);

    // int count = 400;
    // 主循环
    while (1) {
        timer_callback();
        // if (websocket_client_is_connected()) {
        //     for (int i = count; i > 0; i--) {
        //         if (i == 1) {
        //             count = 0;
        //         }
        //         int cb_count = i % 10;
        //         if (cb_count == 0) {
        //             timer_callback();
        //         }
        //         audio_message_send(test_am, test_code, 1600);
        //         // vTaskDelay(pdMS_TO_TICKS(25));
        //     }
            
        // }
        
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}



// WiFi事件处理函数
static void wifi_event_handler(void* handler_args, esp_event_base_t base, 
                             int32_t id, void* event_data)
{
    if (base != APP_EVENTS) {
        return;
    }

    switch (id) {
        case APP_EVENT_WIFI_READY:
            ESP_LOGI(TAG, "WiFi准备就绪");
            break;

        case APP_EVENT_WIFI_CONNECTED:
            ESP_LOGI(TAG, "WiFi已连接");
            break;

        case APP_EVENT_WIFI_GOT_IP: {
            esp_ip4_addr_t *ip = (esp_ip4_addr_t *)event_data;
            ESP_LOGI(TAG, "获取IP地址: " IPSTR, IP2STR(ip));
            init_ntp();
            break;
        }

        case APP_EVENT_WIFI_DISCONNECTED:
            ESP_LOGW(TAG, "WiFi连接断开");
            break;

        default:
            break;
    }
}

static void ws_send_first_config()
{
    char buff[1024] = {0x00};
    char mid[UUID_STRING_LEN +1];
    uuid_generate(mid);
    int ret = CLIENT_VOICE_CHAT_UPDATE_FIRST_JSON_STRING(buff, mid, get_uid(), get_did(), NULL, NULL, get_botid());
    websocket_client_send_text(buff, ret);
    return;
}

// WebSocket事件处理函数
static void websocket_event_handler(void* handler_args, esp_event_base_t base, 
                                  int32_t id, void* event_data)
{
    if (base != APP_EVENTS) {
        return;
    }

    switch (id) {
        case APP_EVENT_NTP_SYNC_START:
            ESP_LOGI(TAG, "开始NTP时间同步...");
            break;

        case APP_EVENT_NTP_SYNC_SUCCESS:
            ESP_LOGI(TAG, "NTP时间同步成功，开始WebSocket连接");
            ws_connect_start();
            break;

        case APP_EVENT_NTP_SYNC_FAILED:
            ESP_LOGE(TAG, "NTP时间同步失败");
            break;

        case APP_EVENT_WS_CONNECTED:
            ESP_LOGI(TAG, "WebSocket已连接");
            ws_send_first_config();
            break;

        case APP_EVENT_WS_DISCONNECTED:
            ESP_LOGW(TAG, "WebSocket连接断开");
            break;

        case APP_EVENT_WS_DATA: {
            app_event_ws_data_t *ws_data = (app_event_ws_data_t *)event_data;
            if (ws_data->is_text) {
                ESP_LOGI(TAG, "收到WebSocket文本数据: %.*s", 
                        ws_data->data_len, (char *)ws_data->data);
            } else {
                ESP_LOGI(TAG, "收到WebSocket二进制数据，长度: %d", ws_data->data_len);
            }
            break;
        }

        case APP_EVENT_WS_ERROR:
            ESP_LOGE(TAG, "WebSocket错误");
            break;

        default:
            break;
    }
}

// BLE事件处理函数
static void ble_event_handler(void* handler_args, esp_event_base_t base,
                            int32_t id, void* event_data)
{
    if (base != APP_EVENTS) {
        return;
    }

    switch (id) {
        case APP_EVENT_BLE_READY:
            ESP_LOGI(TAG, "BLE准备就绪");
            break;

        case APP_EVENT_BLE_SCAN_START:
            ESP_LOGI(TAG, "开始BLE扫描...");
            break;

        case APP_EVENT_BLE_SCAN_RESULT: {
            app_event_ble_scan_result_t *scan_result = (app_event_ble_scan_result_t *)event_data;
            ESP_LOGI(TAG, "发现BLE设备: " ESP_BD_ADDR_STR ", RSSI: %d",
                    ESP_BD_ADDR_HEX(scan_result->bda), scan_result->rssi);
            break;
        }

        case APP_EVENT_BLE_SCAN_COMPLETE:
            ESP_LOGI(TAG, "BLE扫描完成");
            break;

        case APP_EVENT_BLE_CONNECTED:
            ESP_LOGI(TAG, "BLE已连接");
            break;

        case APP_EVENT_BLE_DISCONNECTED:
            ESP_LOGW(TAG, "BLE连接断开");
            break;

        case APP_EVENT_BLE_MTU_UPDATED: {
            app_event_ble_mtu_t *mtu_event = (app_event_ble_mtu_t *)event_data;
            ESP_LOGI(TAG, "BLE MTU已更新: %d", mtu_event->mtu);
            break;
        }

        case APP_EVENT_BLE_DATA: {
            app_event_ble_data_t *ble_data = (app_event_ble_data_t *)event_data;
            ESP_LOGI(TAG, "收到BLE数据，长度: %d", ble_data->data_len);
            break;
        }

        case APP_EVENT_BLE_ERROR: {
            app_event_ble_error_t *error = (app_event_ble_error_t *)event_data;
            ESP_LOGE(TAG, "BLE错误: %s", error->description);
            break;
        }

        default:
            break;
    }
}