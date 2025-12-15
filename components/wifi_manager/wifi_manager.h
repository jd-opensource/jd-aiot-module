#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include "esp_wifi.h"
#include "esp_event.h"
#include "freertos/event_groups.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_SSID_MAX_LEN       128
#define WIFI_PASSWORD_MAX_LEN   128

/* WiFi 状态枚举 */
typedef enum {
    WIFI_MGR_IDLE = 0,
    WIFI_MGR_CONNECTING,
    WIFI_MGR_CONNECTED,
    WIFI_MGR_DISCONNECTED,
    WIFI_MGR_FAILED
} wifi_mgr_state_t;

/* WiFi 事件枚举 */
typedef enum {
    WIFI_MGR_EVENT_CONNECTING = 0,
    WIFI_MGR_EVENT_CONNECTED,
    WIFI_MGR_EVENT_DISCONNECTED,
    WIFI_MGR_EVENT_FAILED,
    WIFI_MGR_EVENT_GOT_IP,
    WIFI_MGR_EVENT_SCAN_DONE
} wifi_mgr_event_t;

/* WiFi 配置结构 */
typedef struct {
    char ssid[WIFI_SSID_MAX_LEN];
    char password[WIFI_PASSWORD_MAX_LEN];
    bool auto_reconnect;
    uint32_t reconnect_interval_ms;
} wifi_mgr_config_t;

/* WiFi 状态信息 */
typedef struct {
    wifi_mgr_state_t state;
    char ssid[WIFI_SSID_MAX_LEN];
    int8_t rssi;
    esp_ip4_addr_t ip;
    uint32_t reconnect_count;
} wifi_mgr_status_t;

/* WiFi 扫描结果 */
typedef struct {
    char ssid[WIFI_SSID_MAX_LEN];
    int8_t rssi;
    wifi_auth_mode_t auth_mode;
    bool is_open;
} wifi_mgr_ap_info_t;

/* 事件回调函数 */
typedef void (*wifi_mgr_event_cb_t)(wifi_mgr_event_t event, void *data);

/* ==================== 核心接口 ==================== */

/**
 * @brief 初始化 WiFi 管理器
 */
esp_err_t wifi_manager_init(void);

/**
 * @brief 反初始化 WiFi 管理器
 */
void wifi_manager_deinit(void);

/**
 * @brief 连接 WiFi (支持动态配置)
 */
esp_err_t wifi_manager_connect_with_config(const wifi_mgr_config_t *config);

/**
 * @brief 快速连接 WiFi
 */
esp_err_t wifi_manager_connect(const char *ssid, const char *password);

/**
 * @brief 断开连接
 */
esp_err_t wifi_manager_disconnect(void);

/**
 * @brief 启动 WiFi
 * @note 独立的WiFi启动接口，用于配网超时后重启WiFi连接
 * @return ESP_OK 成功，其他值表示失败
 */
esp_err_t wifi_manager_start_wifi(void);

/**
 * @brief 停止 WiFi
 * @note 独立的WiFi停止接口，用于配网超时停止WiFi连接
 * @return ESP_OK 成功，其他值表示失败
 */
esp_err_t wifi_manager_stop_wifi(void);

/**
 * @brief 获取连接状态
 */
wifi_mgr_state_t wifi_manager_get_state(void);

/**
 * @brief 检查是否已连接
 */
bool wifi_manager_is_connected(void);

/**
 * @brief 获取详细状态
 */
esp_err_t wifi_manager_get_status(wifi_mgr_status_t *status);

/**
 * @brief 获取信号强度
 */
int8_t wifi_manager_get_rssi(void);
/**
 * @brief 获取IPV4地址
 * 
 * @param ip 
 */
void wifi_manager_get_ip(char *ip_addr, size_t len);

void wifi_manager_get_netmask(char *netmask, size_t len);

void wifi_manager_get_mac(char *mac_str, size_t len);

/* ==================== 扫描接口 ==================== */

/**
 * @brief 启动 WiFi 扫描
 */
esp_err_t wifi_manager_start_scan(const char *target_ssid);

/**
 * @brief 获取扫描结果
 */
esp_err_t wifi_manager_get_scan_results(wifi_mgr_ap_info_t *ap_list, uint16_t *count);

/**
 * @brief 检查 SSID 是否可用
 */
bool wifi_manager_is_ssid_available(const char *ssid);

/* ==================== 配置管理 ==================== */

/**
 * @brief 保存配置到 NVS
 */
int wifi_manager_save_config(const char *ssid, const char *psk);

/**
 * @brief 从 NVS 加载配置
 */
int wifi_manage_load_config(char ssid[WIFI_SSID_MAX_LEN], char psk[WIFI_PASSWORD_MAX_LEN]);

/**
 * @brief 清除保存的配置
 */
int wifi_manager_clear_config(void);

/* ==================== 事件回调 ==================== */

/**
 * @brief 注册事件回调
 */
esp_err_t wifi_manager_register_callback(wifi_mgr_event_cb_t callback);

/**
 * @brief 注销事件回调
 */
esp_err_t wifi_manager_unregister_callback(void);

/* ==================== 重连控制 ==================== */

/**
 * @brief 设置自动重连
 */
esp_err_t wifi_manager_set_auto_reconnect(bool enabled);

/**
 * @brief 设置重连参数
 */
esp_err_t wifi_manager_set_reconnect_params(uint32_t interval_ms);

/**
 * @brief 手动重连
 */
esp_err_t wifi_manager_reconnect(void);

#ifdef __cplusplus
}
#endif

#endif /* WIFI_MANAGER_H */