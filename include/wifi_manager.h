#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "freertos/event_groups.h"
#include "app_events.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief WiFi管理器配置结构
 */
typedef struct {
    const char *ssid;      // WiFi SSID
    const char *password;  // WiFi密码
    bool auto_reconnect;   // 是否自动重连
    uint32_t reconnect_interval; // 重连间隔(ms)
} wifi_manager_config_t;

/**
 * @brief 初始化WiFi管理器
 * 
 * @param config WiFi配置参数
 * @return esp_err_t 返回初始化结果
 */
esp_err_t wifi_manager_init(wifi_manager_config_t *config);

/**
 * @brief 启动WiFi连接
 * 
 * @return esp_err_t 返回启动结果
 */
esp_err_t wifi_manager_start(void);

/**
 * @brief 停止WiFi连接
 * 
 * @return esp_err_t 返回停止结果
 */
esp_err_t wifi_manager_stop(void);

/**
 * @brief 清理WiFi管理器资源
 */
void wifi_manager_deinit(void);

/**
 * @brief 获取WiFi连接状态
 * 
 * @return true WiFi已连接
 * @return false WiFi未连接
 */
bool wifi_manager_is_connected(void);

/**
 * @brief 获取当前WiFi信号强度
 * 
 * @return int8_t 信号强度(RSSI)，-1表示获取失败
 */
int8_t wifi_manager_get_rssi(void);

#ifdef __cplusplus
}
#endif

#endif /* WIFI_MANAGER_H */