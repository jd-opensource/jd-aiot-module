/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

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

#include "udp_sender.h"

#include "state.h"


#define RECONNECT_TIMER_PERIOD_MS   50000
#define SCAN_DEFAULT_MAX_AP_NUM     10

/* 扫描模式枚举，用于互斥控制 */
typedef enum {
    SCAN_MODE_NONE = 0,    /* 无扫描 */
    SCAN_MODE_PERIODIC,    /* 定时循环扫描运行中 */
    SCAN_MODE_BLOCKING,    /* 阻塞式扫描（产测），无定时扫描 */
    SCAN_MODE_BLOCKED,     /* 定时扫描被暂停，阻塞扫描占用中 */
} scan_mode_t;

struct wifi_mananger  {
    char ssid[WIFI_SSID_MAX_LEN + 1];
    char psk[WIFI_PASSWORD_MAX_LEN + 1];
    joyinside_timer_t *timer;
    wifi_state_t status;
    wifi_fail_type_t state_code;

    int reconnect_flag;

    int retry_count;

    char ip[32];
    char mask[32];
    char gw[32];
    char mac[18];

    
    joyinside_timer_t *scan_timer;
    wifi_mgr_scan_config_t scan_cfg;
    wifi_mgr_ap_info_t *scan_results;  /* 缓存的扫描结果（堆内存） */
    uint16_t scan_result_count;        /* 缓存的 AP 数量 */
    uint16_t scan_max_ap_num;          /* 最大 AP 数量 */
    scan_mode_t scan_mode;             /* 当前扫描模式（互斥） */
};

typedef struct wifi_mananger wifi_mananger_t;

wifi_mananger_t *_global_wifi_manager = NULL;

/* 内部函数声明 */
static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data);

static void scan_interval_timer_callback(joyinside_timer_t *t, void *p);
static void do_one_scan(void);
static void free_scan_results(void);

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
    _global_wifi_manager->state_code = JOYINSIDE_WIFI_FAIL_INTERNAL;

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
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    uint8_t mac[6];
    esp_err_t err = esp_wifi_get_mac(WIFI_IF_STA, mac); // 或者使用 WIFI_IF_AP 获取AP接口的MAC地址
    if (err == ESP_OK) {
        snprintf(_global_wifi_manager->mac,
                sizeof(_global_wifi_manager->mac),
                "%02x:%02x:%02x:%02x:%02x:%02x", 
                mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    }
    ntp_init();
    udp_sender_open();
    return ESP_OK;
}

void wifi_manager_stop(void)
{
    // 先停止扫描并释放扫描资源（规约12）
    wifi_manager_stop_scan();
    joyinside_log_info("wifi_manager_stop");
    esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler);
    esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler);
    esp_wifi_stop();
    udp_sender_close();
}

void wifi_manager_deinit(void)
{
    joyinside_log_info("Deinit WiFi Manager");
    wifi_manager_stop();

    esp_wifi_deinit();
}

joyinside_err_t wifi_manager_connect(const char *ssid, const char *psk)
{
    joyinside_err_t ret = JOYINSIDE_ERR_INVALID_ARG;
    
    if (!_global_wifi_manager) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    if (_global_wifi_manager->status == JOYINSIDE_WIFI_STATE_CONNECTING) {
        return JOYINSIDE_ERR_OK;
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
    wifi_config.sta.threshold.rssi = -75;
    memset(wifi_config.sta.sae_h2e_identifier, 0x00, sizeof(wifi_config.sta.sae_h2e_identifier));
    if (esp_wifi_set_config(WIFI_IF_STA, &wifi_config) == ESP_OK) {
        ret = esp_wifi_connect();
        if (ret != ESP_OK) {
            _global_wifi_manager->status = JOYINSIDE_WIFI_STATE_FAILED;
            joyinside_set_event(JOYINSIDE_EVENT_WIFI_CONNECT_FAILED);
            wifi_manager_timer_reset();
        } else {
            _global_wifi_manager->status = JOYINSIDE_WIFI_STATE_CONNECTING;
            joyinside_set_event(JOYINSIDE_EVENT_WIFI_CONNECTING);
        }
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

static void wifi_classify_reason(uint8_t reason)
{
    switch (reason) {
        case WIFI_REASON_BEACON_TIMEOUT:
        case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
            joyinside_log_err("wifi rssi <= -75");
            _global_wifi_manager->state_code = JOYINSIDE_WIFI_FAIL_WEAK_SIGNAL;
            return;
        case WIFI_REASON_NO_AP_FOUND:
            joyinside_log_err("AP not found");
            _global_wifi_manager->state_code = JOYINSIDE_WIFI_FAIL_AP_NOT_FOUND;
            return;
        case WIFI_REASON_AUTH_FAIL:
        case WIFI_REASON_HANDSHAKE_TIMEOUT:
        case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
            joyinside_log_err("password error");
            _global_wifi_manager->state_code = JOYINSIDE_WIFI_FAIL_AUTH_FAILED;
            return;
        case WIFI_REASON_ASSOC_FAIL:
        case WIFI_REASON_CONNECTION_FAIL:
        case WIFI_REASON_AUTH_EXPIRE:
        case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
        case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
        default:
            joyinside_log_err("wifi connect failed");
            _global_wifi_manager->state_code = JOYINSIDE_WIFI_FAIL_CONNECT_FAILED;
            return;
    }
}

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
                _global_wifi_manager->state_code = JOYINSIDE_WIFI_FAIL_CONNECTED;
                joyinside_set_event(JOYINSIDE_EVENT_WIFI_CONNECTED);
                wifi_manager_timer_reset();
                break;
                
            case WIFI_EVENT_STA_DISCONNECTED:
                joyinside_log_info("WIFI disconnect.\n");
                _global_wifi_manager->status = JOYINSIDE_WIFI_STATE_DISCONNECTED;
                _global_wifi_manager->state_code = JOYINSIDE_WIFI_FAIL_DISCONNECT;
                joyinside_set_event(JOYINSIDE_EVENT_WIFI_DISCONNECT);
                //wifi_manager_connect(NULL, NULL); //
                wifi_event_sta_disconnected_t* dis_event = (wifi_event_sta_disconnected_t*) event_data;
                joyinside_log_err("Wifi disconnect , reason: %d", dis_event->reason);  
                wifi_classify_reason(dis_event->reason);

                wifi_manager_timer_reset();            
                break;

            case WIFI_EVENT_SCAN_DONE:
                joyinside_log_info("WIFI_EVENT_SCAN_DONE");
                // 仅在定时扫描模式下处理 SCAN_DONE 事件，阻塞扫描由 wifi_scan_target 自行读取结果
                if (_global_wifi_manager->scan_mode != SCAN_MODE_PERIODIC || _global_wifi_manager->scan_results == NULL) {
                    break;
                }
                {
                    uint16_t ap_count = _global_wifi_manager->scan_max_ap_num;
                    wifi_ap_record_t *ap_records = malloc(sizeof(wifi_ap_record_t) * ap_count);
                    if (ap_records == NULL) {
                        break;
                    }
                    esp_wifi_scan_get_ap_records(&ap_count, ap_records);
                    for (uint16_t i = 0; i < ap_count; i++) {
                        strncpy(_global_wifi_manager->scan_results[i].ssid,
                                (char *)ap_records[i].ssid,
                                WIFI_SSID_MAX_LEN - 1);
                        _global_wifi_manager->scan_results[i].ssid[WIFI_SSID_MAX_LEN - 1] = '\0';
                        _global_wifi_manager->scan_results[i].rssi = ap_records[i].rssi;
                        _global_wifi_manager->scan_results[i].auth_mode = ap_records[i].authmode;
                        _global_wifi_manager->scan_results[i].is_open = (ap_records[i].authmode == WIFI_AUTH_OPEN);
                    }
                    _global_wifi_manager->scan_result_count = ap_count;
                    free(ap_records);
                    joyinside_log_info("Scan done, found %d APs", ap_count);
                    // if (g_wifi_ctx.event_callback) {
                    //     g_wifi_ctx.event_callback(WIFI_MGR_EVENT_SCAN_DONE, NULL);
                    // }
                }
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
                _global_wifi_manager->state_code = JOYINSIDE_WIFI_FAIL_CONNECTED;
                joyinside_set_event(JOYINSIDE_EVENT_WIFI_NET_READY);
                wifi_manager_timer_reset();
            }break;
        }
    }
    //wifi_manager_timer_reset();

    return;
}

wifi_state_t wifi_manager_status_get(void)
{
    return _global_wifi_manager?_global_wifi_manager->status:JOYINSIDE_WIFI_STATE_IDLE;
}

wifi_fail_type_t wifi_manager_fail_get(void)
{
    return _global_wifi_manager?_global_wifi_manager->state_code:JOYINSIDE_WIFI_FAIL_INTERNAL;
}

int wifi_manager_is_connected()
{
    if (_global_wifi_manager && 
        _global_wifi_manager->status >= JOYINSIDE_WIFI_STATE_GOT_IP) {
        return 1;
    }
    return 0;
}

esp_err_t wifi_manager_start_scan(const wifi_mgr_scan_config_t *config)
{
    if (config == NULL || !_global_wifi_manager) {
        return ESP_ERR_INVALID_ARG;
    }
    memcpy(&_global_wifi_manager->scan_cfg, config, sizeof(wifi_mgr_scan_config_t));
    /* 阻塞扫描进行中，不允许启动定时扫描 */
    if (_global_wifi_manager->scan_mode == SCAN_MODE_BLOCKING) {
        joyinside_log_err("wifi_scan_target is in progress, cannot start periodic scan");
        return ESP_ERR_INVALID_STATE;
    }

    // 若已在定时扫描，先停止旧扫描
    if (_global_wifi_manager->scan_mode == SCAN_MODE_PERIODIC) {
        wifi_manager_stop_scan();
    }

    // 保存最大 AP 数量，若为 0 则使用默认值
    _global_wifi_manager->scan_max_ap_num = (config->max_ap_num != 0) ? config->max_ap_num : SCAN_DEFAULT_MAX_AP_NUM;

    // 分配扫描结果内存
    _global_wifi_manager->scan_results = malloc(sizeof(wifi_mgr_ap_info_t) * _global_wifi_manager->scan_max_ap_num);
    if (_global_wifi_manager->scan_results == NULL) {
        return ESP_ERR_NO_MEM;
    }

    _global_wifi_manager->scan_mode = SCAN_MODE_PERIODIC;
    _global_wifi_manager->scan_result_count = 0;

    // 立即触发第一次扫描
    do_one_scan();

    _global_wifi_manager->scan_timer = joyinside_timer_create("bws", 
                                        config->interval_ms, scan_interval_timer_callback, NULL);

    #if 0
    // 创建扫描间隔定时器（自动重载）
    if (_global_wifi_manager->scan_timer != NULL) {
        xTimerDelete(_global_wifi_manager->scan_timer, 0);
        _global_wifi_manager->scan_timer = NULL;
    }
    _global_wifi_manager->scan_timer = xTimerCreate("wifi_scan",
                                         pdMS_TO_TICKS(config->interval_ms),
                                         pdTRUE, NULL, scan_interval_timer_callback);
    xTimerStart(_global_wifi_manager->scan_timer, 0);

    // 若设置了总时长，创建总时长定时器（单次）
    if (config->total_duration_ms > 0) {
        if (_global_wifi_manager->scan_total_timer != NULL) {
            xTimerDelete(_global_wifi_manager->scan_total_timer, 0);
            _global_wifi_manager->scan_total_timer = NULL;
        }
        _global_wifi_manager->scan_total_timer = xTimerCreate("wifi_scan_total",
                                                    pdMS_TO_TICKS(config->total_duration_ms),
                                                    pdFALSE, NULL, scan_total_timer_callback);
        xTimerStart(_global_wifi_manager->scan_total_timer, 0);
    }
    #endif
    
    return ESP_OK;
}

esp_err_t wifi_manager_stop_scan(void)
{
    if (_global_wifi_manager->scan_mode != SCAN_MODE_PERIODIC) {
        return ESP_OK;
    }

    _global_wifi_manager->scan_mode = SCAN_MODE_NONE;

    joyinside_timer_stop(_global_wifi_manager->scan_timer);
    joyinside_timer_free(_global_wifi_manager->scan_timer);

    // 停止正在进行的 WiFi 扫描（忽略返回值）
    esp_wifi_scan_stop();

    // 释放缓存内存
    free_scan_results();

    joyinside_log_info("WiFi scan stopped");
    return ESP_OK;
}

esp_err_t wifi_manager_get_scan_result(const wifi_mgr_ap_info_t **ap_list, uint16_t *ap_count)
{
    if (ap_list == NULL || ap_count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (_global_wifi_manager->scan_results == NULL || _global_wifi_manager->scan_result_count == 0) {
        return ESP_ERR_INVALID_STATE;
    }

    *ap_list = _global_wifi_manager->scan_results;
    *ap_count = _global_wifi_manager->scan_result_count;
    return ESP_OK;
}

int wifi_scan_target(const char *target_ssid)
{
    bool periodic_was_active = (_global_wifi_manager->scan_mode == SCAN_MODE_PERIODIC);

    if (periodic_was_active) {
        /* 暂停定时扫描定时器（不删除，保留剩余时长恢复后继续） */
        if (_global_wifi_manager->scan_timer != NULL) {
            joyinside_timer_stop(_global_wifi_manager->scan_timer);
        }        
        /* 等待当前可能正在进行的异步扫描结束，再启动阻塞扫描 */
        esp_wifi_scan_stop();
        /* 标记为"定时扫描被阻塞扫描暂停"模式 */
        _global_wifi_manager->scan_mode = SCAN_MODE_BLOCKED;
        joyinside_log_info("Periodic scan paused for blocking scan");
    } else if (_global_wifi_manager->scan_mode == SCAN_MODE_BLOCKING ||
               _global_wifi_manager->scan_mode == SCAN_MODE_BLOCKED) {
        /* 另一个阻塞扫描正在进行，拒绝重入 */
        joyinside_log_err("Blocking scan already in progress");
        return -127;
    } else {
        /* SCAN_MODE_NONE，直接进入阻塞模式 */
        _global_wifi_manager->scan_mode = SCAN_MODE_BLOCKING;
    }

    joyinside_log_info("Start blocking WiFi scan, ssid: %s", target_ssid);
    wifi_scan_config_t scan_config = {
        .channel = 0,
        .show_hidden = true,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };
    if (strlen(target_ssid) != 0) {
        scan_config.ssid = (uint8_t *)target_ssid;
    } else {
        scan_config.ssid = NULL;
    }

    esp_wifi_scan_start(&scan_config, true);  /* 阻塞直到扫描完成 */

    uint16_t ap_num = 1;
    wifi_ap_record_t ap_info;
    esp_wifi_scan_get_ap_records(&ap_num, &ap_info);

    joyinside_log_debug("SSID:%s RSSI:%d CH:%d\n",
        ap_info.ssid,
        ap_info.rssi,
        ap_info.primary);

    if (periodic_was_active) {
        /* 恢复定时扫描：重新启动定时器 */
        _global_wifi_manager->scan_mode = SCAN_MODE_PERIODIC;
        if (_global_wifi_manager->scan_timer != NULL) {
            joyinside_timer_reset(_global_wifi_manager->scan_timer, _global_wifi_manager->scan_cfg.interval_ms);
        }
        joyinside_log_info("Periodic scan resumed after blocking scan");
    } else {
        _global_wifi_manager->scan_mode = SCAN_MODE_NONE;
    }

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

static void scan_interval_timer_callback(joyinside_timer_t *t, void *p)
{
    if (!_global_wifi_manager || _global_wifi_manager->scan_mode != SCAN_MODE_PERIODIC) {
        wifi_manager_stop_scan();
        return;
    }
    do_one_scan();
    if (_global_wifi_manager->scan_cfg.total_duration_ms > 0) {
        _global_wifi_manager->scan_cfg.scan_ms += _global_wifi_manager->scan_cfg.interval_ms;
        if (_global_wifi_manager->scan_cfg.scan_ms < _global_wifi_manager->scan_cfg.total_duration_ms) {
            joyinside_timer_reset(t, _global_wifi_manager->scan_cfg.interval_ms);
        } else {
            wifi_manager_stop_scan();
        }
    }
}

static void do_one_scan(void)
{
    if (!_global_wifi_manager || _global_wifi_manager->scan_mode != SCAN_MODE_PERIODIC) {
        return;
    }

    joyinside_log_info("Triggering WiFi scan");

    wifi_scan_config_t scan_cfg = {
        .channel = 0,
        .show_hidden = true,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };
    esp_wifi_scan_start(&scan_cfg, false);
}

static void free_scan_results(void)
{
    if (_global_wifi_manager->scan_results != NULL) {
        free(_global_wifi_manager->scan_results);
        _global_wifi_manager->scan_results = NULL;
    }
    _global_wifi_manager->scan_result_count = 0;
}
