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
    char psk[WIFI_PASSWORD_MAX_LEN];
    int8_t rssi;
    esp_ip4_addr_t ip;
    uint32_t reconnect_count;
    uint32_t reconnect_interval_ms;
} wifi_mgr_status_t;

/* WiFi 扫描结果 */
typedef struct {
    char ssid[WIFI_SSID_MAX_LEN];
    int8_t rssi;
    wifi_auth_mode_t auth_mode;
    bool is_open;
} wifi_mgr_ap_info_t;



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
esp_err_t wifi_manager_connect_with_config(char *ssid, char *psk);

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


#ifdef __cplusplus
}
#endif

#endif /* WIFI_MANAGER_H */