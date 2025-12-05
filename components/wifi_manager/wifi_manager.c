#include <string.h>
#include <stdint.h>
#include <ctype.h>
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"

#include "joyinside_log.h"
#include "joyinside_event.h"

#include "state.h"

/* 内部函数声明 */
static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data);

/* ==================== 核心接口实现 ==================== */

esp_err_t wifi_manager_init(void)
{
    joyinside_log_info("Init WiFi Manager");
    
    // 初始化 TCP/IP 栈
    esp_netif_init();
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    
    // 创建默认 WiFi STA 网络接口
    esp_netif_create_default_wifi_sta();
    
    // 初始化 WiFi
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    
    // 注册事件处理器
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));
    
    // 设置 WiFi 模式
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());

    return ESP_OK;
}

void wifi_manager_deinit(void)
{
    joyinside_log_info("Deinit WiFi Manager");
    esp_wifi_stop();
    esp_wifi_deinit();
}

esp_err_t wifi_manager_connect(const char *ssid, const char *psk)
{
    joyinside_log_debug("start connect wifi: %s, psk: %s", ssid?ssid:"NULL", psk?psk:"NULL");
    if (!ssid) {
        return ESP_ERR_INVALID_ARG;
    }
    
    wifi_config_t wifi_config = {0};
    strncpy((char*)wifi_config.sta.ssid, ssid, sizeof(wifi_config.sta.ssid) - 1);
    strncpy((char*)wifi_config.sta.password, psk, sizeof(wifi_config.sta.password) - 1);
    //wifi_config.sta.sae_pwe_h2e = ESP_WIFI_SAE_MODE;
    //wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_WPA3_PSK;
    wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));

    joyinside_set_event(JOYINSIDE_EVENT_WIFI_CONNECTING);
    
    return esp_wifi_connect();
}

esp_err_t wifi_manager_disconnect(void)
{
    joyinside_log_info("wifi disconnect");
    return esp_wifi_disconnect();
}

int8_t wifi_manager_get_rssi(void)
{
    wifi_ap_record_t ap_info;
    if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
        return ap_info.rssi;
    }
    
    return 0;
}

/* ==================== 内部函数实现 ==================== */

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    if ( event_base == WIFI_EVENT ) {
        switch (event_id) {
            case WIFI_EVENT_STA_START:
                //joyinside_log_info("WIFI_EVENT_STA_START");
                break;
                
            case WIFI_EVENT_STA_CONNECTED:
                joyinside_log_info("Wifi connected.");
                joyinside_set_event(JOYINSIDE_EVENT_WIFI_CONNECTED);
                break;
                
            case WIFI_EVENT_STA_DISCONNECTED:
                joyinside_log_info("WIFI disconnect.\n");
                joyinside_set_event(JOYINSIDE_EVENT_WIFI_DISCONNECT);                
                break;
                
            case WIFI_EVENT_SCAN_DONE:
            
                break;
                
            default:
                break;
        }
    } else if (event_base == IP_EVENT ) {
        switch(event_id) {
            case IP_EVENT_STA_GOT_IP:
            {
                ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
                joyinside_log_info("IP_EVENT_STA_GOT_IP: " IPSTR, IP2STR(&event->ip_info.ip));

                joyinside_set_event(JOYINSIDE_EVENT_NET_CONNECTED_SUCCESS);
            }break;
        }
    }
}

