#include <string.h>
#include <stdint.h>
#include <ctype.h>
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include <esp_log.h>

#include "joyinside_log.h"
#include "joyinside_event.h"
#include "joyinside_timer.h"

#include "wifi_manager.h"

#include "state.h"

typedef enum {
    JOYINSIDE_WIFI_STATE_IDLE = 0,
    JOYINSIDE_WIFI_STATE_CONNECTING,
    JOYINSIDE_WIFI_STATE_DISCONNECTED,
    JOYINSIDE_WIFI_STATE_FAILED,
    JOYINSIDE_WIFI_STATE_CONNECTED,
    JOYINSIDE_WIFI_STATE_GOT_IP             //WIFI success
} wifi_state_t;

struct wifi_mananger  {
    char ssid[32];
    char psk[64];
    joyinside_timer_t *timer;
    wifi_state_t status;

    int reconnect_flag;

    int retry_count;

    char ip[32];
    char mask[32];
    char gw[32];
    char mac[18];
};

typedef struct wifi_mananger wifi_mananger_t;

wifi_mananger_t *_global_wifi_manager = NULL;

/* 内部函数声明 */
static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data);

#define SUCCESS_RETRY_CHECK_TIME 60

static void wifi_manager_timer_reset()
{
    if (_global_wifi_manager->status >= JOYINSIDE_WIFI_STATE_CONNECTED ) {
        joyinside_timer_reset(_global_wifi_manager->timer, SUCCESS_RETRY_CHECK_TIME * 1000);
        return;
    } else if (_global_wifi_manager->status == JOYINSIDE_WIFI_STATE_CONNECTING ) {
        //TDB: check the connect time and staus, if too long need to stop it.
        return;
    }
    if (!_global_wifi_manager->reconnect_flag) {
        //don't need to reconnect, so don't to reset the timer
        joyinside_timer_stop(_global_wifi_manager->timer);
        return;
    }
    //Disconnect, check to reconnect
    //wifi_manager_connect();
    #define RETRY_INTERVAL 5
    #define RETRY_MAX 60
    int retry_time = ( _global_wifi_manager->retry_count == 0 ) ? 0: _global_wifi_manager->retry_count;
    retry_time = ((retry_time * RETRY_INTERVAL) > (RETRY_MAX)) ? (RETRY_MAX) : (retry_time * RETRY_INTERVAL);
    _global_wifi_manager->retry_count ++;
    joyinside_timer_reset(_global_wifi_manager->timer, retry_time * 1000);
    return;
}

/* ==================== 核心接口实现 ==================== */
static void wifi_manager_timer_cb(joyinside_timer_t *, void *)
{
    if (_global_wifi_manager->status >= JOYINSIDE_WIFI_STATE_CONNECTED ) {
        // Check has the ip
        esp_netif_ip_info_t ip_info;
        esp_netif_get_ip_info(esp_netif_get_handle_from_ifkey("WIFI_STA_DEF"), &ip_info);
        if (ip_info.ip.addr == 0) {
            joyinside_log_err("WIFI timer Can't find the ip, disconnect and retry connect wifi.");
            esp_wifi_disconnect();
        }        
    } else if (_global_wifi_manager->status == JOYINSIDE_WIFI_STATE_CONNECTING ) {
        // do nothings
    } else {
        wifi_manager_connect(NULL, NULL);
    }
    wifi_manager_timer_reset();
    return;
}

void ntp_init();
joyinside_err_t wifi_manager_init(void)
{  
    if (_global_wifi_manager) {
        joyinside_log_warn("wifi manager is already initialized.");
        return JOYINSIDE_ERR_FAIL;
    }

    joyinside_log_info("Init WiFi Manager");

    _global_wifi_manager = (wifi_mananger_t *)malloc(sizeof(wifi_mananger_t));
    if (!_global_wifi_manager) {
        joyinside_log_err("OOM at alloc wifi manager.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    memset(_global_wifi_manager, 0x00, sizeof(wifi_mananger_t));

    _global_wifi_manager->timer = joyinside_timer_create("wifi_timer", 0, wifi_manager_timer_cb, NULL);
    if (!_global_wifi_manager->timer) {
        joyinside_log_err("Create wifi mananger timer failed.\n");
        return JOYINSIDE_ERR_FAIL;
    }
    _global_wifi_manager->reconnect_flag = 1; //default reconnect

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

    uint8_t mac[6];
    esp_err_t err = esp_wifi_get_mac(WIFI_IF_STA, mac); // 或者使用 WIFI_IF_AP 获取AP接口的MAC地址
    if (err == ESP_OK) {
        snprintf(_global_wifi_manager->mac,
                sizeof(_global_wifi_manager->mac),
                "%02x:%02x:%02x:%02x:%02x:%02x", 
                mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    }
    ntp_init();
    return ESP_OK;
}

void wifi_manager_deinit(void)
{
    joyinside_log_info("Deinit WiFi Manager");
    esp_wifi_stop();
    esp_wifi_deinit();
}

joyinside_err_t wifi_manager_connect(const char *ssid, const char *psk)
{
    joyinside_err_t ret = JOYINSIDE_ERR_INVALID_ARG;
    
    if (!_global_wifi_manager) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    // 已在连接中：若是同一个 SSID，去重直接返回；不同 SSID 才往下走切换流程
    if (_global_wifi_manager->status == JOYINSIDE_WIFI_STATE_CONNECTING) {
        if (ssid && strcmp(ssid, _global_wifi_manager->ssid) == 0) {
            return JOYINSIDE_ERR_OK;
        }
    }
    if (_global_wifi_manager->status == JOYINSIDE_WIFI_STATE_GOT_IP ||
        _global_wifi_manager->status == JOYINSIDE_WIFI_STATE_CONNECTED) {
        esp_wifi_disconnect();
    }
    joyinside_timer_stop(_global_wifi_manager->timer);
    _global_wifi_manager->reconnect_flag = 1;

    joyinside_log_debug("start connect wifi: %s, psk: %s", ssid?ssid:"NULL", psk?psk:"NULL");
    if ( ssid ) {
        memset(_global_wifi_manager->ssid, 0x00, sizeof(_global_wifi_manager->ssid));
        memset(_global_wifi_manager->psk, 0x00, sizeof(_global_wifi_manager->psk));
        strncpy(_global_wifi_manager->ssid, ssid, sizeof(_global_wifi_manager->ssid) - 1);
        if (psk) {
            strncpy(_global_wifi_manager->psk, psk, sizeof(_global_wifi_manager->psk) - 1);
        }
    }

    if (strlen(_global_wifi_manager->ssid) <= 0) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }

    joyinside_log_info("Start to connect wifi: %s", _global_wifi_manager->ssid);

    wifi_config_t wifi_config = {0};
    strncpy((char*)wifi_config.sta.ssid, _global_wifi_manager->ssid, sizeof(wifi_config.sta.ssid));
    strncpy((char*)wifi_config.sta.password, _global_wifi_manager->psk, sizeof(wifi_config.sta.password));
    wifi_config.sta.threshold.authmode = 4; // WIFI_AUTH_WPA_WPA2_PSK;
    wifi_config.sta.sae_pwe_h2e = 3; //WPA3_SAE_PWE_BOTH;
    memset(wifi_config.sta.sae_h2e_identifier, 0x00, sizeof(wifi_config.sta.sae_h2e_identifier));
    
    // 先看下底层 STA 是否在连接中（不论软件 status），如果是先断开再 set_config，
    // 否则 IDF 会以 ESP_ERR_WIFI_STATE(0x3006) 拒绝 set_config
    wifi_ap_record_t ap_info;
    if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK ||
        _global_wifi_manager->status == JOYINSIDE_WIFI_STATE_CONNECTING) {
        esp_wifi_disconnect();
    }

    esp_err_t cfg_ret = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    if (cfg_ret!= ESP_OK) {
        joyinside_log_err("esp_wifi_set_config failed: 0x%x", cfg_ret);
        _global_wifi_manager->status = JOYINSIDE_WIFI_STATE_FAILED;
        return JOYINSIDE_ERR_FAIL;
    }

    ret = esp_wifi_connect();
    if (ret != ESP_OK) {
        _global_wifi_manager->status = JOYINSIDE_WIFI_STATE_FAILED;
        joyinside_set_event(JOYINSIDE_EVENT_WIFI_CONNECT_FAILED);
        wifi_manager_timer_reset();
    } else {
        _global_wifi_manager->status = JOYINSIDE_WIFI_STATE_CONNECTING;
        joyinside_set_event(JOYINSIDE_EVENT_WIFI_CONNECTING);
    }

    return ret;
}

joyinside_err_t wifi_manager_disconnect()
{
    joyinside_log_info("wifi disconnect");
    if (_global_wifi_manager) {
        joyinside_timer_stop(_global_wifi_manager->timer);
        _global_wifi_manager->reconnect_flag = 0;
    }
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

char *wifi_manager_get_ip(void)
{
    return _global_wifi_manager?_global_wifi_manager->ip:NULL;
}

char *wifi_manager_get_mask(void)
{
    return _global_wifi_manager?_global_wifi_manager->mask:NULL;
}

char *wifi_manager_get_mac(void)
{
    return _global_wifi_manager?_global_wifi_manager->mac:NULL;
}

char *wifi_manager_get_gw(void)
{
    return _global_wifi_manager?_global_wifi_manager->gw:NULL;
}


/* ==================== 内部函数实现 ==================== */

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    if ( event_base == WIFI_EVENT ) {
        switch (event_id) {
            case WIFI_EVENT_STA_START:
                //joyinside_log_debug("WIFI_EVENT_STA_START");
                break;
                
            case WIFI_EVENT_STA_CONNECTED:
                _global_wifi_manager->retry_count = 0;
                joyinside_log_info("Wifi connected.");
                _global_wifi_manager->status = JOYINSIDE_WIFI_STATE_CONNECTED;
                joyinside_set_event(JOYINSIDE_EVENT_WIFI_CONNECTED);
                wifi_manager_timer_reset();
                break;
                
            case WIFI_EVENT_STA_DISCONNECTED:
                joyinside_log_info("WIFI disconnect.\n");
                _global_wifi_manager->status = JOYINSIDE_WIFI_STATE_DISCONNECTED;
                joyinside_set_event(JOYINSIDE_EVENT_WIFI_DISCONNECT);
                //wifi_manager_connect(NULL, NULL); //
                wifi_event_sta_disconnected_t* dis_event = (wifi_event_sta_disconnected_t*) event_data;
                joyinside_log_err("Wifi connect failed, reason: %d", dis_event->reason);   
                wifi_manager_timer_reset();            
                break;
            case JOYINSIDE_WIFI_STATE_FAILED:
                _global_wifi_manager->status = JOYINSIDE_WIFI_STATE_FAILED;
                joyinside_set_event(JOYINSIDE_EVENT_WIFI_CONNECT_FAILED);
                wifi_manager_timer_reset();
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
                memset(_global_wifi_manager->ip, 0x00, sizeof(_global_wifi_manager->ip));
                memset(_global_wifi_manager->mask, 0x00,  sizeof(_global_wifi_manager->mask));
                memset(_global_wifi_manager->gw, 0x00, sizeof(_global_wifi_manager->gw));

                snprintf(_global_wifi_manager->ip, sizeof(_global_wifi_manager->ip), IPSTR, IP2STR(&event->ip_info.ip));
                snprintf(_global_wifi_manager->mask, sizeof(_global_wifi_manager->mask), IPSTR, IP2STR(&event->ip_info.netmask));
                snprintf(_global_wifi_manager->gw, sizeof(_global_wifi_manager->gw), IPSTR, IP2STR(&event->ip_info.gw));

                joyinside_log_info("DHCP success(ip %s, mask: %s, gw: %s)",
                    _global_wifi_manager->ip, _global_wifi_manager->mask, _global_wifi_manager->gw);

                _global_wifi_manager->status = JOYINSIDE_WIFI_STATE_GOT_IP;
                joyinside_set_event(JOYINSIDE_EVENT_WIFI_NET_READY);
                wifi_manager_timer_reset();
            }break;
        }
    }
    //wifi_manager_timer_reset();

    return;
}

int wifi_manager_is_connected()
{
    if (_global_wifi_manager && 
        _global_wifi_manager->status >= JOYINSIDE_WIFI_STATE_GOT_IP) {
        return 1;
    }
    return 0;
}

int wifi_scan_target(const char *target_ssid)
{
    //esp_wifi_start();
    joyinside_log_info("Start WiFi scan, ssid: %s", target_ssid);
    wifi_scan_config_t scan_config = {
        // .ssid = (uint8_t *)target_ssid,
        .channel = 0,
        .show_hidden = true,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };
    if (strlen(target_ssid) != 0) {
        scan_config.ssid = (uint8_t *)target_ssid;
    } else {
        scan_config.ssid = NULL;
    }

    esp_wifi_scan_start(&scan_config, true);

    uint16_t ap_num = 1;
    wifi_ap_record_t ap_info;
    esp_wifi_scan_get_ap_records(&ap_num, &ap_info);

    joyinside_log_debug("SSID:%s RSSI:%d CH:%d\n",
        ap_info.ssid,
        ap_info.rssi,
        ap_info.primary);
    

    if (ap_num == 0) {
        return -127;
    }

    return ap_info.rssi;
}

int wifi_manager_is_connecting()
{
    if (_global_wifi_manager && 
        _global_wifi_manager->status == JOYINSIDE_WIFI_STATE_CONNECTING) {
        return 1;
    }
    return 0;
}
