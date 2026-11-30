/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include "esp_wifi.h"
#include "esp_event.h"
#include "freertos/event_groups.h"

#include "joyinside_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_SSID_MAX_LEN       32
#define WIFI_PASSWORD_MAX_LEN   64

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
    uint32_t scan_ms;             /**< 已扫描时长 */
    uint16_t max_ap_num;          /**< 最大保存 AP 数量 */
} wifi_mgr_scan_config_t;

/**
 * @brief 初始化 WiFi 管理器
 */
joyinside_err_t wifi_manager_init(void);

void wifi_manager_stop(void);

typedef enum {
    JOYINSIDE_WIFI_STATE_IDLE = 0,
    JOYINSIDE_WIFI_STATE_CONNECTING,
    JOYINSIDE_WIFI_STATE_DISCONNECTED,
    JOYINSIDE_WIFI_STATE_FAILED,
    JOYINSIDE_WIFI_STATE_CONNECTED,
    JOYINSIDE_WIFI_STATE_GOT_IP             //WIFI success
} wifi_state_t;

typedef enum {
    JOYINSIDE_WIFI_FAIL_CONNECTED = 0x0,
    JOYINSIDE_WIFI_FAIL_DISCONNECT = 0x1,
    JOYINSIDE_WIFI_FAIL_IP_NOT_FOUND = 0x2,
    JOYINSIDE_WIFI_FAIL_WEAK_SIGNAL = 0x3,
    JOYINSIDE_WIFI_FAIL_AP_NOT_FOUND,
    JOYINSIDE_WIFI_FAIL_AUTH_FAILED,
    JOYINSIDE_WIFI_FAIL_CONNECT_FAILED,
    JOYINSIDE_WIFI_FAIL_INTERNAL = 0xFF
} wifi_fail_type_t;

/**
 * @brief 获取当前状态
 */
wifi_state_t wifi_manager_status_get(void);

/**
 * @brief 获取当前错误
 */
wifi_fail_type_t wifi_manager_fail_get(void);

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

/**
 * @brief 启动定时循环 WiFi 扫描
 * @param config 扫描配置，包含总时长、间隔、最大AP数量
 * @return ESP_OK 成功，其他失败
 */
esp_err_t wifi_manager_start_scan(const wifi_mgr_scan_config_t *config);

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


int wifi_manager_is_connecting();

#ifdef __cplusplus
}
#endif

#endif /* WIFI_MANAGER_H */