#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include "esp_wifi.h"
#include "esp_event.h"
#include "freertos/event_groups.h"

#include "joyinside_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 WiFi 管理器
 */
joyinside_err_t wifi_manager_init(void);

void wifi_manager_stop(void);

/**
 * @brief 反初始化 WiFi 管理器
 */
void wifi_manager_deinit(void);

/**
 * @brief 快速连接 WiFi
 */
joyinside_err_t wifi_manager_connect(const char *ssid, const char *password);

/**
 * @brief 断开连接
 */
joyinside_err_t wifi_manager_disconnect(void);

/**
 * @brief 判断WIFI是否正常连接
 */
int wifi_manager_is_connected(void);

/**
 * @brief 获取信号强度
 */
int8_t wifi_manager_get_rssi(void);

char *wifi_manager_get_ip(void);

char *wifi_manager_get_mask(void);

char *wifi_manager_get_mac(void);

char *wifi_manager_get_gw(void);


int wifi_scan_target(const char *target_ssid);

int wifi_manager_is_connecting();

#ifdef __cplusplus
}
#endif

#endif /* WIFI_MANAGER_H */