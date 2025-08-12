#include <string.h>
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "wifi_manager.h"
#include "app_events.h"

static const char *TAG = "wifi_manager";
static esp_netif_t *s_sta_netif = NULL;
static bool s_is_connected = false;
static wifi_manager_config_t s_wifi_config;
static bool s_is_initialized = false;

static void wifi_event_handler(void* arg, esp_event_base_t event_base,
                             int32_t event_id, void* event_data)
{
    if (event_base == WIFI_EVENT) {
        switch (event_id) {
            case WIFI_EVENT_STA_START:
                ESP_LOGI(TAG, "WiFi站点模式启动");
                esp_wifi_connect();
                esp_event_post(APP_EVENTS, APP_EVENT_WIFI_READY, NULL, 0, portMAX_DELAY);
                break;

            case WIFI_EVENT_STA_CONNECTED:
                ESP_LOGI(TAG, "[DEBUG] WiFi已连接到AP - 检查连接状态");
                wifi_ap_record_t ap_info;
                if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
                    ESP_LOGI(TAG, "[DEBUG] 已连接到AP: %s", (char *)ap_info.ssid);
                }
                esp_event_post(APP_EVENTS, APP_EVENT_WIFI_CONNECTED, NULL, 0, portMAX_DELAY);
                break;

            case WIFI_EVENT_STA_DISCONNECTED:
                ESP_LOGI(TAG, "WiFi连接断开");
                s_is_connected = false;
                esp_event_post(APP_EVENTS, APP_EVENT_WIFI_DISCONNECTED, NULL, 0, portMAX_DELAY);
                
                if (s_wifi_config.auto_reconnect) {
                    ESP_LOGI(TAG, "尝试重新连接...");
                    esp_wifi_connect();
                }
                break;

            default:
                break;
        }
    } else if (event_base == IP_EVENT) {
        if (event_id == IP_EVENT_STA_GOT_IP) {
            ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
            ESP_LOGI(TAG, "[DEBUG] 获取IP地址:" IPSTR, IP2STR(&event->ip_info.ip));
            
            // 检查网络接口状态
            ESP_LOGI(TAG, "[DEBUG] 网络接口 %p 获取到IP地址", s_sta_netif);
            
            s_is_connected = true;
            esp_event_post(APP_EVENTS, APP_EVENT_WIFI_GOT_IP, &event->ip_info.ip, sizeof(esp_ip4_addr_t), portMAX_DELAY);
        }
    }
}

esp_err_t wifi_manager_init(wifi_manager_config_t *config)
{
    ESP_LOGI(TAG, "开始初始化WiFi管理器...");
    
    if (s_is_initialized) {
        ESP_LOGE(TAG, "WiFi管理器已经初始化");
        return ESP_ERR_INVALID_STATE;
    }

    if (!config || !config->ssid || !config->password) {
        ESP_LOGE(TAG, "无效的WiFi配置");
        return ESP_ERR_INVALID_ARG;
    }

    // 保存配置
    memcpy(&s_wifi_config, config, sizeof(wifi_manager_config_t));

    // 创建默认WiFi站点接口
    ESP_LOGI(TAG, "[DEBUG] 开始创建WiFi网络接口");
    s_sta_netif = esp_netif_create_default_wifi_sta();
    if (s_sta_netif == NULL) {
        ESP_LOGE(TAG, "[DEBUG] 网络接口创建失败");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "[DEBUG] 网络接口创建成功: %p", s_sta_netif);

    // 初始化WiFi
    ESP_LOGI(TAG, "[DEBUG] 开始初始化WiFi堆栈");
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    
    // 检查并确保TCP/IP适配器初始化
    ESP_LOGI(TAG, "[DEBUG] 确保TCP/IP适配器初始化");
    esp_err_t ret = esp_netif_init();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "[DEBUG] TCP/IP适配器初始化失败: %s", esp_err_to_name(ret));
        return ret;
    }
    ESP_LOGI(TAG, "[DEBUG] TCP/IP适配器已就绪");
    
    ret = esp_wifi_init(&cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "[DEBUG] WiFi初始化失败: %s", esp_err_to_name(ret));
        return ret;
    }
    ESP_LOGI(TAG, "[DEBUG] WiFi堆栈初始化成功");

    // 注册事件处理程序
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    // 配置WiFi站点模式
    wifi_config_t wifi_config = {
        .sta = {
            .threshold.authmode = WIFI_AUTH_WPA2_PSK,
            .pmf_cfg = {
                .capable = true,
                .required = false
            },
        },
    };
    
    // 复制SSID和密码到配置结构
    strncpy((char *)wifi_config.sta.ssid, config->ssid, sizeof(wifi_config.sta.ssid) - 1);
    strncpy((char *)wifi_config.sta.password, config->password, sizeof(wifi_config.sta.password) - 1);

    // 设置WiFi模式
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));

    s_is_initialized = true;
    ESP_LOGI(TAG, "WiFi管理器初始化成功");
    return ESP_OK;
}

esp_err_t wifi_manager_start(void)
{
    if (!s_is_initialized) {
        ESP_LOGE(TAG, "WiFi管理器未初始化");
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = esp_wifi_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "启动WiFi失败: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "WiFi启动成功");
    return ESP_OK;
}

esp_err_t wifi_manager_stop(void)
{
    if (!s_is_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = esp_wifi_stop();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "停止WiFi失败: %s", esp_err_to_name(ret));
        return ret;
    }

    s_is_connected = false;
    ESP_LOGI(TAG, "WiFi已停止");
    return ESP_OK;
}

void wifi_manager_deinit(void)
{
    if (!s_is_initialized) {
        return;
    }

    esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler);
    esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler);
    
    esp_wifi_stop();
    esp_wifi_deinit();
    
    esp_netif_destroy_default_wifi(s_sta_netif);
    s_sta_netif = NULL;
    
    s_is_initialized = false;
    s_is_connected = false;
    
    ESP_LOGI(TAG, "WiFi管理器已清理");
}

bool wifi_manager_is_connected(void)
{
    return s_is_connected;
}

int8_t wifi_manager_get_rssi(void)
{
    if (!s_is_connected) {
        return -1;
    }

    wifi_ap_record_t ap_info;
    if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
        return ap_info.rssi;
    }
    
    return -1;
}