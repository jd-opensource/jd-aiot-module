#include <string.h>
#include <stdint.h>
#include <ctype.h>
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "esp_mac.h"

#include "wifi_manager.h"
#include "hal_log.h"
#include "dev_info.h"
#include "hal_kv_db.h"


#define RECONNECT_TIMER_PERIOD_MS 50000

/* 内部状态结构 */
typedef struct {
    wifi_mgr_state_t state;
    wifi_mgr_config_t config;
    wifi_mgr_event_cb_t event_callback;
    TimerHandle_t reconnect_timer;
    bool initialized;
    esp_netif_t *sta_netif;
    wifi_mgr_ap_info_t *scan_results;
    uint16_t scan_count;
} wifi_manager_ctx_t;

static wifi_manager_ctx_t g_wifi_ctx = {0};

/* 内部函数声明 */
static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data);
static void ip_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data);
static void reconnect_timer_callback(TimerHandle_t timer);
static void set_state_and_notify(wifi_mgr_state_t new_state);
static esp_err_t start_reconnect_timer(void);
static void stop_reconnect_timer(void);

/* ==================== 核心接口实现 ==================== */

esp_err_t wifi_manager_init(void)
{
    if (g_wifi_ctx.initialized) {
        return ESP_OK;
    }

    hal_log_info("Init WiFi Manager");
    
    // 初始化 TCP/IP 栈
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    
    // 创建默认 WiFi STA 网络接口
    g_wifi_ctx.sta_netif = esp_netif_create_default_wifi_sta();
    
    // 初始化 WiFi
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    
    // 注册事件处理器
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &ip_event_handler, NULL));
    
    // 设置 WiFi 模式
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    
    // 创建重连定时器
    g_wifi_ctx.reconnect_timer = xTimerCreate("wifi_reconnect", 
                                              pdMS_TO_TICKS(RECONNECT_TIMER_PERIOD_MS),
                                              pdFALSE, NULL, reconnect_timer_callback);
    
    g_wifi_ctx.state = WIFI_MGR_IDLE;
    g_wifi_ctx.initialized = true;
    
    hal_log_info("WiFi manager init success");
    return ESP_OK;
}

void wifi_manager_deinit(void)
{
    if (!g_wifi_ctx.initialized) {
        return;
    }
    
    hal_log_info("Deinit WiFi Manager");
    
    stop_reconnect_timer();
    if (g_wifi_ctx.reconnect_timer) {
        xTimerDelete(g_wifi_ctx.reconnect_timer, 0);
        g_wifi_ctx.reconnect_timer = NULL;
    }
    
    esp_wifi_stop();
    esp_wifi_deinit();
    
    if (g_wifi_ctx.scan_results) {
        free(g_wifi_ctx.scan_results);
        g_wifi_ctx.scan_results = NULL;
    }
    
    memset(&g_wifi_ctx, 0, sizeof(g_wifi_ctx));
}

esp_err_t wifi_manager_connect_with_config(const wifi_mgr_config_t *config)
{
    if (!g_wifi_ctx.initialized || !config) {
        return ESP_ERR_INVALID_ARG;
    }
    
    hal_log_info("Connecting WiFi: %s", config->ssid);
    
    // 保存配置
    memcpy(&g_wifi_ctx.config, config, sizeof(wifi_mgr_config_t));
    
    // 配置 WiFi
    wifi_config_t wifi_config = {0};
    strncpy((char*)wifi_config.sta.ssid, config->ssid, sizeof(wifi_config.sta.ssid) - 1);
    strncpy((char*)wifi_config.sta.password, config->password, sizeof(wifi_config.sta.password) - 1);
    wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    
    set_state_and_notify(WIFI_MGR_CONNECTING);
    return esp_wifi_connect();
}

esp_err_t wifi_manager_connect(const char *ssid, const char *password)
{
    if (!ssid) {
        return ESP_ERR_INVALID_ARG;
    }
    
    wifi_mgr_config_t config = {
        .auto_reconnect = true,
        .reconnect_interval_ms = 3000,
    };
    
    strncpy(config.ssid, ssid, sizeof(config.ssid) - 1);
    if (password) {
        strncpy(config.password, password, sizeof(config.password) - 1);
    }
    
    esp_err_t ret = wifi_manager_connect_with_config(&config);
    if (ret != ESP_OK) {
        hal_log_err("Connecting WiFi Failed: %s", esp_err_to_name(ret));
    }
    
    return ret;
}

esp_err_t wifi_manager_disconnect(void)
{
    if (!g_wifi_ctx.initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    
    hal_log_info("wifi_manager_disconnect");
    stop_reconnect_timer();
    g_wifi_ctx.config.auto_reconnect = false;
    
    return esp_wifi_disconnect();
}

wifi_mgr_state_t wifi_manager_get_state(void)
{
    return g_wifi_ctx.state;
}

bool wifi_manager_is_connected(void)
{
    return g_wifi_ctx.state == WIFI_MGR_CONNECTED;
}

esp_err_t wifi_manager_get_status(wifi_mgr_status_t *status)
{
    if (!status) {
        return ESP_ERR_INVALID_ARG;
    }
    
    status->state = g_wifi_ctx.state;
    strncpy(status->ssid, g_wifi_ctx.config.ssid, sizeof(status->ssid) - 1);
    
    if (g_wifi_ctx.state == WIFI_MGR_CONNECTED) {
        wifi_ap_record_t ap_info;
        if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
            status->rssi = ap_info.rssi;
        }
        
        esp_netif_ip_info_t ip_info;
        if (esp_netif_get_ip_info(g_wifi_ctx.sta_netif, &ip_info) == ESP_OK) {
            status->ip = ip_info.ip;
        }
    }
    
    return ESP_OK;
}

esp_err_t wifi_manager_start_wifi(void)
{
    if (!g_wifi_ctx.initialized) {
        hal_log_err("WiFi Manager is not Init");
        return ESP_ERR_INVALID_STATE;
    }
    
    hal_log_info("Start WiFi");
    
    esp_err_t ret = esp_wifi_start();
    if (ret != ESP_OK) {
        hal_log_err("esp_wifi_start Failed: %s", esp_err_to_name(ret));
        return ret;
    }
    esp_wifi_set_ps(WIFI_PS_NONE);
    
    // 更新状态为空闲状态
    set_state_and_notify(WIFI_MGR_IDLE);
    
    hal_log_info("WiFi Start success");
    return ESP_OK;
}

esp_err_t wifi_manager_stop_wifi(void)
{
    if (!g_wifi_ctx.initialized) {
        hal_log_err("WiFi Manager is not Init");
        return ESP_ERR_INVALID_STATE;
    }
    
    hal_log_info("Stop WiFi");
    
    // 停止重连定时器
    stop_reconnect_timer();
    
    // 停止 WiFi
    esp_err_t ret = esp_wifi_stop();
    if (ret != ESP_OK) {
        hal_log_err("esp_wifi_stop Failed: %s", esp_err_to_name(ret));
        return ret;
    }
    
    // 更新状态为空闲状态
    set_state_and_notify(WIFI_MGR_IDLE);
    
    hal_log_info("WiFi Stop Success");
    return ESP_OK;
}

int8_t wifi_manager_get_rssi(void)
{
    if (g_wifi_ctx.state != WIFI_MGR_CONNECTED) {
        return 0;
    }
    
    wifi_ap_record_t ap_info;
    if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
        return ap_info.rssi;
    }
    
    return 0;
}

void wifi_manager_get_ip(char *ip_addr, size_t len)
{
    esp_netif_ip_info_t ip_info;
    if (esp_netif_get_ip_info(g_wifi_ctx.sta_netif, &ip_info) == ESP_OK) {
        snprintf(ip_addr, len, IPSTR, IP2STR(&ip_info.ip));
    } else {
        strncpy(ip_addr, "0.0.0.0", len);
    }
}

void wifi_manager_get_netmask(char *netmask, size_t len)
{
    esp_netif_ip_info_t ip_info;
    if (esp_netif_get_ip_info(g_wifi_ctx.sta_netif, &ip_info) == ESP_OK) {
        snprintf(netmask, len, IPSTR, IP2STR(&ip_info.netmask));
    } else {
        strncpy(netmask, "0.0.0.0", len);
    }
}

void wifi_manager_get_mac(char *mac_str, size_t len)
{
    uint8_t mac[6];
    if (esp_wifi_get_mac(ESP_IF_WIFI_STA, mac) == ESP_OK) {
        snprintf(mac_str, len, "%02X:%02X:%02X:%02X:%02X:%02X",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    } else {
        strncpy(mac_str, "00:00:00:00:00:00", len);
    }
}

/* ==================== 扫描接口实现 ==================== */

esp_err_t wifi_manager_start_scan(const char *target_ssid)
{
    if (!g_wifi_ctx.initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    hal_log_info("Start WiFi scan");

    wifi_scan_config_t scan_config = {
        .ssid = (uint8_t *)target_ssid,
        .channel = 0,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };
    return esp_wifi_scan_start(&scan_config, false);
}

// esp_err_t wifi_manager_start_scan(void)
// {
//     if (!g_wifi_ctx.initialized) {
//         return ESP_ERR_INVALID_STATE;
//     }
    
//     hal_log_info("Start WiFi scan");
    
//     wifi_scan_config_t scan_config = {
//         .ssid = NULL,
//         .bssid = NULL,
//         .channel = 0,
//         .show_hidden = false
//     };
    
//     return esp_wifi_scan_start(&scan_config, false);
// }

esp_err_t wifi_manager_get_scan_results(wifi_mgr_ap_info_t *ap_list, uint16_t *count)
{
    if (!ap_list || !count) {
        return ESP_ERR_INVALID_ARG;
    }
    
    if (!g_wifi_ctx.scan_results || g_wifi_ctx.scan_count == 0) {
        *count = 0;
        return ESP_OK;
    }
    
    uint16_t copy_count = (*count < g_wifi_ctx.scan_count) ? *count : g_wifi_ctx.scan_count;
    memcpy(ap_list, g_wifi_ctx.scan_results, copy_count * sizeof(wifi_mgr_ap_info_t));
    *count = copy_count;
    
    return ESP_OK;
}

bool wifi_manager_is_ssid_available(const char *ssid)
{
    if (!ssid || !g_wifi_ctx.scan_results) {
        return false;
    }
    
    for (uint16_t i = 0; i < g_wifi_ctx.scan_count; i++) {
        if (strcmp(g_wifi_ctx.scan_results[i].ssid, ssid) == 0) {
            return true;
        }
    }
    
    return false;
}

/* ==================== 配置管理实现 ==================== */

int wifi_manager_save_config(const char *ssid, const char *psk)
{
    if (ssid == NULL) {
        hal_kv_del(KV_SSID);
        return -1;
    }
    if (psk == NULL) {
        hal_kv_del(KV_PSK);
        return -1;
    }

    int ret = hal_kv_set(KV_SSID, ssid, strlen(ssid) + 1);
    ret += hal_kv_set(KV_PSK, psk, strlen(psk) + 1);
    return ret;
}

int wifi_manage_load_config(char ssid[WIFI_SSID_MAX_LEN], char psk[WIFI_PASSWORD_MAX_LEN])
{
    int len = WIFI_SSID_MAX_LEN;
    int ret = hal_kv_get(KV_SSID, ssid, &len);
    if (ret == 0) {
        ssid[len] = '\0';
    } else {
        hal_log_info("no save ssid");
        return ret;
    }
    len = WIFI_PASSWORD_MAX_LEN;
    ret = hal_kv_get(KV_PSK, psk, &len);
    if (ret == 0) {
        psk[len] = '\0';
    } else {
        hal_log_info("no save psk");
        return ret;
    }
    return ret;
}

int wifi_manager_clear_config(void)
{
    int ret = hal_kv_del(KV_SSID);
    ret += hal_kv_del(KV_PSK);
    return ret;
}

/* ==================== 事件回调实现 ==================== */

esp_err_t wifi_manager_register_callback(wifi_mgr_event_cb_t callback)
{
    g_wifi_ctx.event_callback = callback;
    return ESP_OK;
}

esp_err_t wifi_manager_unregister_callback(void)
{
    g_wifi_ctx.event_callback = NULL;
    return ESP_OK;
}

/* ==================== 重连控制实现 ==================== */

esp_err_t wifi_manager_set_auto_reconnect(bool enabled)
{
    g_wifi_ctx.config.auto_reconnect = enabled;
    if (!enabled) {
        stop_reconnect_timer();
    }
    return ESP_OK;
}

esp_err_t wifi_manager_set_reconnect_params(uint32_t interval_ms)
{
    g_wifi_ctx.config.reconnect_interval_ms = interval_ms;
    return ESP_OK;
}

esp_err_t wifi_manager_reconnect(void)
{
    if (!g_wifi_ctx.initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    
    hal_log_info("wifi_manager_reconnect");
    return esp_wifi_connect();
}

/* ==================== 内部函数实现 ==================== */

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    switch (event_id) {
        case WIFI_EVENT_STA_START:
            hal_log_info("WIFI_EVENT_STA_START");
            break;
            
        case WIFI_EVENT_STA_CONNECTED:
            hal_log_info("WIFI_EVENT_STA_CONNECTED");
            set_state_and_notify(WIFI_MGR_CONNECTED);
            stop_reconnect_timer();
            break;
            
        case WIFI_EVENT_STA_DISCONNECTED:
            hal_log_info("WIFI_EVENT_STA_DISCONNECTED");
            set_state_and_notify(WIFI_MGR_DISCONNECTED);
            
            if (g_wifi_ctx.config.auto_reconnect) {
                start_reconnect_timer();
            } else {
                set_state_and_notify(WIFI_MGR_FAILED);
            }
            break;
            
        case WIFI_EVENT_SCAN_DONE:
            hal_log_info("WIFI_EVENT_SCAN_DONE");
            
            uint16_t number = 0;
            esp_wifi_scan_get_ap_num(&number);
            
            if (g_wifi_ctx.scan_results) {
                free(g_wifi_ctx.scan_results);
            }
            
            g_wifi_ctx.scan_results = malloc(number * sizeof(wifi_mgr_ap_info_t));
            if (g_wifi_ctx.scan_results) {
                wifi_ap_record_t *ap_records = malloc(number * sizeof(wifi_ap_record_t));
                if (ap_records) {
                    esp_wifi_scan_get_ap_records(&number, ap_records);
                    
                    for (uint16_t i = 0; i < number; i++) {
                        strncpy(g_wifi_ctx.scan_results[i].ssid, (char*)ap_records[i].ssid, 
                               sizeof(g_wifi_ctx.scan_results[i].ssid) - 1);
                        g_wifi_ctx.scan_results[i].rssi = ap_records[i].rssi;
                        g_wifi_ctx.scan_results[i].auth_mode = ap_records[i].authmode;
                        g_wifi_ctx.scan_results[i].is_open = (ap_records[i].authmode == WIFI_AUTH_OPEN);
                        hal_log_warn("ssid:%s, rssi:%d, auth_mode:%d, is_open:%d", g_wifi_ctx.scan_results[i].ssid, 
                            g_wifi_ctx.scan_results[i].rssi, g_wifi_ctx.scan_results[i].auth_mode, g_wifi_ctx.scan_results[i].is_open);
                    }
                    
                    free(ap_records);
                }
                g_wifi_ctx.scan_count = number;
            }
            
            if (g_wifi_ctx.event_callback) {
                g_wifi_ctx.event_callback(WIFI_MGR_EVENT_SCAN_DONE, &number);
            }
            break;
            
        default:
            break;
    }
}

static void ip_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    if (event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        hal_log_info("IP_EVENT_STA_GOT_IP: " IPSTR, IP2STR(&event->ip_info.ip));
        
        if (g_wifi_ctx.event_callback) {
            g_wifi_ctx.event_callback(WIFI_MGR_EVENT_GOT_IP, &event->ip_info.ip);
        }
    }
}

static void reconnect_timer_callback(TimerHandle_t timer)
{
    hal_log_info("Reconnect WiFi; SSID:%s", g_wifi_ctx.config.ssid);
    
    set_state_and_notify(WIFI_MGR_CONNECTING);
    esp_wifi_connect();
}

static void set_state_and_notify(wifi_mgr_state_t new_state)
{
    if (g_wifi_ctx.state != new_state) {
        g_wifi_ctx.state = new_state;
        
        if (g_wifi_ctx.event_callback) {
            wifi_mgr_event_t event;
            switch (new_state) {
                case WIFI_MGR_CONNECTING:
                    event = WIFI_MGR_EVENT_CONNECTING;
                    break;
                case WIFI_MGR_CONNECTED:
                    event = WIFI_MGR_EVENT_CONNECTED;
                    break;
                case WIFI_MGR_DISCONNECTED:
                    event = WIFI_MGR_EVENT_DISCONNECTED;
                    break;
                case WIFI_MGR_FAILED:
                    event = WIFI_MGR_EVENT_FAILED;
                    break;
                default:
                    return;
            }
            g_wifi_ctx.event_callback(event, NULL);
        }
    }
}

static esp_err_t start_reconnect_timer(void)
{
    if (g_wifi_ctx.reconnect_timer) {
        xTimerChangePeriod(g_wifi_ctx.reconnect_timer, 
                          pdMS_TO_TICKS(g_wifi_ctx.config.reconnect_interval_ms), 0);
        xTimerStart(g_wifi_ctx.reconnect_timer, 0);
        return ESP_OK;
    }
    return ESP_FAIL;
}

static void stop_reconnect_timer(void)
{
    if (g_wifi_ctx.reconnect_timer && xTimerIsTimerActive(g_wifi_ctx.reconnect_timer)) {
        xTimerStop(g_wifi_ctx.reconnect_timer, 0);
    }
}