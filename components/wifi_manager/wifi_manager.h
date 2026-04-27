#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include "esp_wifi.h"
#include "esp_event.h"
#include "freertos/event_groups.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_SSID_MAX_LEN       32
#define WIFI_PASSWORD_MAX_LEN   64

/* WiFi 状态枚举 */
typedef enum {
    WIFI_MGR_IDLE = 0,
    WIFI_MGR_CONNECTING,
    WIFI_MGR_CONNECTED,
    WIFI_MGR_DISCONNECTED,
    WIFI_MGR_FAILED,
    WIFI_MGR_PASSWORD_ERROR,
    WIFI_MGR_SSID_NOT_EXIST
} wifi_mgr_state_t;

/* WiFi 事件枚举 */
typedef enum {
    WIFI_MGR_EVENT_CONNECTING = 0,
    WIFI_MGR_EVENT_CONNECTED,
    WIFI_MGR_EVENT_DISCONNECTED,
    WIFI_MGR_EVENT_FAILED,
    WIFI_MGR_EVENT_GOT_IP,
    WIFI_MGR_EVENT_SCAN_DONE,
    WIFI_MGR_EVENT_PASSWORD_ERROR,
    WIFI_MGR_EVENT_SSID_NOT_EXIST
} wifi_mgr_event_t;

/* WiFi 配置结构 */
typedef struct {
    char ssid[WIFI_SSID_MAX_LEN];
    char password[WIFI_PASSWORD_MAX_LEN];
    bool auto_reconnect;
    uint32_t reconnect_interval_ms;
} wifi_mgr_config_t;

/**
 * @brief WiFi 扫描到的 AP 信息结构体
 */
typedef struct {
    char ssid[WIFI_SSID_MAX_LEN];
    int8_t rssi;
    wifi_auth_mode_t auth_mode;
    bool is_open;
} wifi_mgr_ap_info_t;

/**
 * @brief WiFi 定时循环扫描配置结构体
 */
typedef struct {
    uint32_t total_duration_ms;   /**< 总扫描时长（毫秒），0 表示无限制 */
    uint32_t interval_ms;         /**< 每次扫描间隔（毫秒） */
    uint16_t max_ap_num;          /**< 最大保存 AP 数量 */
} wifi_mgr_scan_config_t;

/**
 * @brief WiFi 事件回调函数类型
 */
typedef void (*wifi_mgr_event_cb_t)(wifi_mgr_event_t event, void *data);

/* ==================== 核心接口 ==================== */

/**
 * @brief 初始化 WiFi 管理器
 * @return ESP_OK 成功，其他失败
 */
esp_err_t wifi_manager_init(void);

/**
 * @brief 反初始化 WiFi 管理器，释放所有资源
 */
void wifi_manager_deinit(void);

/**
 * @brief 使用配置结构体连接 WiFi
 * @param config WiFi 连接配置，包含 SSID、密码、重连策略等
 * @return ESP_OK 成功，其他失败
 */
esp_err_t wifi_manager_connect_with_config(const wifi_mgr_config_t *config);

/**
 * @brief 使用 SSID 和密码连接 WiFi
 * @param ssid     目标网络 SSID
 * @param password 目标网络密码，开放网络传 NULL 或空字符串
 * @return ESP_OK 成功，其他失败
 */
esp_err_t wifi_manager_connect(const char *ssid, const char *password);

/**
 * @brief 断开当前 WiFi 连接
 * @return ESP_OK 成功，其他失败
 */
esp_err_t wifi_manager_disconnect(void);

/**
 * @brief 停止 WiFi 并释放相关资源
 * @return ESP_OK 成功，其他失败
 */
esp_err_t wifi_manager_stop_wifi(void);

void stop_reconnect_timer(void);

/**
 * @brief 获取当前 WiFi 管理器状态
 * @return 当前状态枚举值
 */
wifi_mgr_state_t wifi_manager_get_state(void);

/**
 * @brief 判断当前是否已连接 WiFi
 * @return true 已连接，false 未连接
 */
bool wifi_manager_is_connected(void);

/**
 * @brief 判断当前是否正在连接 WiFi
 * @return true 正在连接，false 未在连接中
 */
bool wifi_manager_is_connecting(void);

/**
 * @brief 获取当前连接的信号强度（RSSI）
 * @return RSSI 值（dBm），未连接时返回 0
 */
int8_t wifi_manager_get_rssi(void);

/**
 * @brief 获取当前 IP 地址字符串
 * @param ip_addr 输出缓冲区
 * @param len     缓冲区长度
 */
void wifi_manager_get_ip(char *ip_addr, size_t len);

/**
 * @brief 获取当前子网掩码字符串
 * @param netmask 输出缓冲区
 * @param len     缓冲区长度
 */
void wifi_manager_get_netmask(char *netmask, size_t len);

/**
 * @brief 获取本机 MAC 地址字符串
 * @param mac_str 输出缓冲区，格式为 "XX:XX:XX:XX:XX:XX"
 * @param len     缓冲区长度
 */
void wifi_manager_get_mac(char *mac_str, size_t len);

/* ==================== 扫描接口 ==================== */

/**
 * @brief 启动定时循环 WiFi 扫描
 * @param config 扫描配置，包含总时长、间隔、最大AP数量
 * @return ESP_OK 成功，其他失败
 */
esp_err_t wifi_manager_start_scan(const wifi_mgr_scan_config_t *config);

/**
 * @brief 阻塞式 WiFi 扫描（用于产测天线功能验证）
 * @param target_ssid 目标 SSID，传入空字符串则扫描所有 AP
 * @return 找到的第一个 AP 的 RSSI（dBm），未找到返回 -127
 */
int wifi_scan_target(const char *target_ssid);

/**
 * @brief 停止定时循环扫描并释放缓存内存
 * @return ESP_OK 成功
 */
esp_err_t wifi_manager_stop_scan(void);

/**
 * @brief 获取缓存的扫描结果
 * @param ap_list   输出：AP 信息数组（调用者传入，不需要释放）
 * @param ap_count  输出：实际 AP 数量
 * @return ESP_OK 成功，ESP_ERR_INVALID_STATE 无数据
 */
esp_err_t wifi_manager_get_scan_result(const wifi_mgr_ap_info_t **ap_list, uint16_t *ap_count);

/* ==================== 配置管理 ==================== */

/**
 * @brief 保存 WiFi 配置到持久化存储
 * @param ssid SSID 字符串
 * @param psk  密码字符串
 * @return 0 成功，非0 失败
 */
int wifi_manager_save_config(const char *ssid, const char *psk);

/**
 * @brief 从持久化存储加载 WiFi 配置
 * @param ssid 输出：SSID 缓冲区，长度至少 WIFI_SSID_MAX_LEN
 * @param psk  输出：密码缓冲区，长度至少 WIFI_PASSWORD_MAX_LEN
 * @return 0 成功，非0 失败
 */
int wifi_manager_load_config(char ssid[WIFI_SSID_MAX_LEN], char psk[WIFI_PASSWORD_MAX_LEN]);

/**
 * @brief 清除持久化存储中的 WiFi 配置
 * @return 0 成功，非0 失败
 */
int wifi_manager_clear_config(void);

/* ==================== 事件回调 ==================== */

/**
 * @brief 注册 WiFi 事件回调函数
 * @param callback 事件回调函数指针
 * @return ESP_OK 成功，其他失败
 */
esp_err_t wifi_manager_register_callback(wifi_mgr_event_cb_t callback);

/**
 * @brief 注销 WiFi 事件回调函数
 * @return ESP_OK 成功，其他失败
 */
esp_err_t wifi_manager_unregister_callback(void);

#ifdef __cplusplus
}
#endif

#endif /* WIFI_MANAGER_H */