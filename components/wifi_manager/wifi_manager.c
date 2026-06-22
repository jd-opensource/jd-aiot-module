#include <string.h>
#include <stdint.h>
#include <ctype.h>
#include <stdlib.h>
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


#define RECONNECT_TIMER_PERIOD_MS   50000
#define SCAN_DEFAULT_MAX_AP_NUM     10

/* 扫描模式枚举，用于互斥控制 */
typedef enum {
    SCAN_MODE_NONE = 0,    /* 无扫描 */
    SCAN_MODE_PERIODIC,    /* 定时循环扫描运行中 */
    SCAN_MODE_BLOCKING,    /* 阻塞式扫描（产测），无定时扫描 */
    SCAN_MODE_BLOCKED,     /* 定时扫描被暂停，阻塞扫描占用中 */
} scan_mode_t;

/* 内部状态结构 */
typedef struct {
    wifi_mgr_state_t state;
    wifi_mgr_config_t config;
    wifi_mgr_event_cb_t event_callback;
    TimerHandle_t reconnect_timer;
    bool initialized;
    esp_netif_t *sta_netif;
    uint16_t scan_count;

    /* 扫描相关字段 */
    TimerHandle_t scan_timer;          /* 扫描间隔定时器 */
    TimerHandle_t scan_total_timer;    /* 扫描总时长定时器 */
    wifi_mgr_ap_info_t *scan_results;  /* 缓存的扫描结果（堆内存） */
    uint16_t scan_result_count;        /* 缓存的 AP 数量 */
    uint16_t scan_max_ap_num;          /* 最大 AP 数量 */
    scan_mode_t scan_mode;             /* 当前扫描模式（互斥） */
} wifi_manager_ctx_t;

static wifi_manager_ctx_t g_wifi_ctx = {0};

/* 内部函数声明 */
static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data);
static void ip_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data);
static void reconnect_timer_callback(TimerHandle_t timer);
static void set_state_and_notify(wifi_mgr_state_t new_state);
static esp_err_t start_reconnect_timer(void);
// static void stop_reconnect_timer(void);
static void scan_interval_timer_callback(TimerHandle_t timer);
static void scan_total_timer_callback(TimerHandle_t timer);
static void do_one_scan(void);
static void free_scan_results(void);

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
    
    // 先停止扫描并释放扫描资源（规约12）
    wifi_manager_stop_scan();

    stop_reconnect_timer();
    if (g_wifi_ctx.reconnect_timer) {
        xTimerDelete(g_wifi_ctx.reconnect_timer, 0);
        g_wifi_ctx.reconnect_timer = NULL;
    }
    
    esp_wifi_stop();
    esp_wifi_deinit();
    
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
    snprintf((char *)wifi_config.sta.ssid, sizeof(wifi_config.sta.ssid), "%s", config->ssid);
    snprintf((char *)wifi_config.sta.password, sizeof(wifi_config.sta.password), "%s", config->password);
    
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    if (err != ESP_OK) {
        hal_log_err("esp_wifi_set_config failed: %s", esp_err_to_name(err));
        return err;
    }
    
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

bool wifi_manager_is_connecting(void)
{
    return g_wifi_ctx.state == WIFI_MGR_CONNECTING;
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

esp_err_t wifi_manager_start_scan(const wifi_mgr_scan_config_t *config)
{
    if (!g_wifi_ctx.initialized || config == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* 阻塞扫描进行中，不允许启动定时扫描 */
    if (g_wifi_ctx.scan_mode == SCAN_MODE_BLOCKING) {
        hal_log_err("wifi_scan_target is in progress, cannot start periodic scan");
        return ESP_ERR_INVALID_STATE;
    }

    // 若已在定时扫描，先停止旧扫描
    if (g_wifi_ctx.scan_mode == SCAN_MODE_PERIODIC) {
        wifi_manager_stop_scan();
    }

    // 保存最大 AP 数量，若为 0 则使用默认值
    g_wifi_ctx.scan_max_ap_num = (config->max_ap_num != 0) ? config->max_ap_num : SCAN_DEFAULT_MAX_AP_NUM;

    // 分配扫描结果内存
    g_wifi_ctx.scan_results = malloc(sizeof(wifi_mgr_ap_info_t) * g_wifi_ctx.scan_max_ap_num);
    if (g_wifi_ctx.scan_results == NULL) {
        return ESP_ERR_NO_MEM;
    }

    g_wifi_ctx.scan_mode = SCAN_MODE_PERIODIC;
    g_wifi_ctx.scan_result_count = 0;

    // 立即触发第一次扫描
    do_one_scan();

    // 创建扫描间隔定时器（自动重载）
    if (g_wifi_ctx.scan_timer != NULL) {
        xTimerDelete(g_wifi_ctx.scan_timer, 0);
        g_wifi_ctx.scan_timer = NULL;
    }
    g_wifi_ctx.scan_timer = xTimerCreate("wifi_scan",
                                         pdMS_TO_TICKS(config->interval_ms),
                                         pdTRUE, NULL, scan_interval_timer_callback);
    xTimerStart(g_wifi_ctx.scan_timer, 0);

    // 若设置了总时长，创建总时长定时器（单次）
    if (config->total_duration_ms > 0) {
        if (g_wifi_ctx.scan_total_timer != NULL) {
            xTimerDelete(g_wifi_ctx.scan_total_timer, 0);
            g_wifi_ctx.scan_total_timer = NULL;
        }
        g_wifi_ctx.scan_total_timer = xTimerCreate("wifi_scan_total",
                                                    pdMS_TO_TICKS(config->total_duration_ms),
                                                    pdFALSE, NULL, scan_total_timer_callback);
        xTimerStart(g_wifi_ctx.scan_total_timer, 0);
    }

    return ESP_OK;
}

esp_err_t wifi_manager_stop_scan(void)
{
    if (g_wifi_ctx.scan_mode != SCAN_MODE_PERIODIC) {
        return ESP_OK;
    }

    g_wifi_ctx.scan_mode = SCAN_MODE_NONE;

    // 停止并删除间隔定时器
    if (g_wifi_ctx.scan_timer != NULL) {
        xTimerStop(g_wifi_ctx.scan_timer, 0);
        xTimerDelete(g_wifi_ctx.scan_timer, 0);
        g_wifi_ctx.scan_timer = NULL;
    }

    // 停止并删除总时长定时器
    if (g_wifi_ctx.scan_total_timer != NULL) {
        xTimerStop(g_wifi_ctx.scan_total_timer, 0);
        xTimerDelete(g_wifi_ctx.scan_total_timer, 0);
        g_wifi_ctx.scan_total_timer = NULL;
    }

    // 停止正在进行的 WiFi 扫描（忽略返回值）
    esp_wifi_scan_stop();

    // 释放缓存内存
    free_scan_results();

    hal_log_info("WiFi scan stopped");
    return ESP_OK;
}

esp_err_t wifi_manager_get_scan_result(const wifi_mgr_ap_info_t **ap_list, uint16_t *ap_count)
{
    if (ap_list == NULL || ap_count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (g_wifi_ctx.scan_results == NULL || g_wifi_ctx.scan_result_count == 0) {
        return ESP_ERR_INVALID_STATE;
    }

    *ap_list = g_wifi_ctx.scan_results;
    *ap_count = g_wifi_ctx.scan_result_count;
    return ESP_OK;
}

int wifi_scan_target(const char *target_ssid)
{
    bool periodic_was_active = (g_wifi_ctx.scan_mode == SCAN_MODE_PERIODIC);

    if (periodic_was_active) {
        /* 暂停定时扫描定时器（不删除，保留剩余时长恢复后继续） */
        if (g_wifi_ctx.scan_timer != NULL) {
            xTimerStop(g_wifi_ctx.scan_timer, 0);
        }
        /* 等待当前可能正在进行的异步扫描结束，再启动阻塞扫描 */
        esp_wifi_scan_stop();
        /* 标记为"定时扫描被阻塞扫描暂停"模式 */
        g_wifi_ctx.scan_mode = SCAN_MODE_BLOCKED;
        hal_log_info("Periodic scan paused for blocking scan");
    } else if (g_wifi_ctx.scan_mode == SCAN_MODE_BLOCKING ||
               g_wifi_ctx.scan_mode == SCAN_MODE_BLOCKED) {
        /* 另一个阻塞扫描正在进行，拒绝重入 */
        hal_log_err("Blocking scan already in progress");
        return -127;
    } else {
        /* SCAN_MODE_NONE，直接进入阻塞模式 */
        g_wifi_ctx.scan_mode = SCAN_MODE_BLOCKING;
    }

    hal_log_info("Start blocking WiFi scan, ssid: %s", target_ssid);
    wifi_scan_config_t scan_config = {
        .channel = 0,
        .show_hidden = false,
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

    hal_log_debug("SSID:%s RSSI:%d CH:%d\n",
        ap_info.ssid,
        ap_info.rssi,
        ap_info.primary);

    if (periodic_was_active) {
        /* 恢复定时扫描：重新启动定时器 */
        g_wifi_ctx.scan_mode = SCAN_MODE_PERIODIC;
        if (g_wifi_ctx.scan_timer != NULL) {
            xTimerStart(g_wifi_ctx.scan_timer, 0);
        }
        hal_log_info("Periodic scan resumed after blocking scan");
    } else {
        g_wifi_ctx.scan_mode = SCAN_MODE_NONE;
    }

    if (ap_num == 0) {
        return -127;
    }

    return ap_info.rssi;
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

int wifi_manager_load_config(char ssid[WIFI_SSID_MAX_LEN], char psk[WIFI_PASSWORD_MAX_LEN])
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
            wifi_event_sta_disconnected_t *event =
                (wifi_event_sta_disconnected_t *)event_data;
            hal_log_info("WiFi disconnected, reason=%d\n", event->reason);
            if (event->reason == WIFI_REASON_AUTH_FAIL || event->reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT) {
                hal_log_err("密码错误");
                set_state_and_notify(WIFI_MGR_PASSWORD_ERROR);
            } else if (event->reason == WIFI_REASON_NO_AP_FOUND) {
                hal_log_err("找不到AP");
                set_state_and_notify(WIFI_MGR_SSID_NOT_EXIST);
            } else if (event->reason == WIFI_REASON_BEACON_TIMEOUT) {
                hal_log_err("Beacon 超时");
            } else if (event->reason == WIFI_REASON_ASSOC_LEAVE) {
                hal_log_err("主动断开");
            }
            break;
            
        case WIFI_EVENT_SCAN_DONE:
            hal_log_info("WIFI_EVENT_SCAN_DONE");
            // 仅在定时扫描模式下处理 SCAN_DONE 事件，阻塞扫描由 wifi_scan_target 自行读取结果
            if (g_wifi_ctx.scan_mode != SCAN_MODE_PERIODIC || g_wifi_ctx.scan_results == NULL) {
                break;
            }
            {
                uint16_t ap_count = g_wifi_ctx.scan_max_ap_num;
                wifi_ap_record_t *ap_records = malloc(sizeof(wifi_ap_record_t) * ap_count);
                if (ap_records == NULL) {
                    break;
                }
                esp_wifi_scan_get_ap_records(&ap_count, ap_records);
                for (uint16_t i = 0; i < ap_count; i++) {
                    strncpy(g_wifi_ctx.scan_results[i].ssid,
                            (char *)ap_records[i].ssid,
                            WIFI_SSID_MAX_LEN - 1);
                    g_wifi_ctx.scan_results[i].ssid[WIFI_SSID_MAX_LEN - 1] = '\0';
                    g_wifi_ctx.scan_results[i].rssi = ap_records[i].rssi;
                    g_wifi_ctx.scan_results[i].auth_mode = ap_records[i].authmode;
                    g_wifi_ctx.scan_results[i].is_open = (ap_records[i].authmode == WIFI_AUTH_OPEN);
                }
                g_wifi_ctx.scan_result_count = ap_count;
                free(ap_records);
                hal_log_info("Scan done, found %d APs", ap_count);
                if (g_wifi_ctx.event_callback) {
                    g_wifi_ctx.event_callback(WIFI_MGR_EVENT_SCAN_DONE, NULL);
                }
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
                case WIFI_MGR_PASSWORD_ERROR:
                    event = WIFI_MGR_EVENT_PASSWORD_ERROR;
                    break;
                case WIFI_MGR_SSID_NOT_EXIST:
                    event = WIFI_MGR_EVENT_SSID_NOT_EXIST;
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

void stop_reconnect_timer(void)
{
    if (g_wifi_ctx.reconnect_timer && xTimerIsTimerActive(g_wifi_ctx.reconnect_timer)) {
        xTimerStop(g_wifi_ctx.reconnect_timer, 0);
    }
}

static void scan_interval_timer_callback(TimerHandle_t timer)
{
    if (g_wifi_ctx.scan_mode != SCAN_MODE_PERIODIC) {
        return;
    }
    do_one_scan();
}

static void scan_total_timer_callback(TimerHandle_t timer)
{
    hal_log_info("WiFi scan total duration expired, stopping scan");
    wifi_manager_stop_scan();
    if (g_wifi_ctx.event_callback) {
        g_wifi_ctx.event_callback(WIFI_MGR_EVENT_SCAN_DONE, NULL);
    }
}

static void do_one_scan(void)
{
    if (g_wifi_ctx.scan_mode != SCAN_MODE_PERIODIC) {
        return;
    }
    hal_log_info("Triggering WiFi scan");
    wifi_scan_config_t scan_cfg = {
        .channel = 0,
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };
    esp_wifi_scan_start(&scan_cfg, false);
}

static void free_scan_results(void)
{
    if (g_wifi_ctx.scan_results != NULL) {
        free(g_wifi_ctx.scan_results);
        g_wifi_ctx.scan_results = NULL;
    }
    g_wifi_ctx.scan_result_count = 0;
}