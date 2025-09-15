#ifndef APP_EVENTS_H
#define APP_EVENTS_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_system.h"
#include "esp_event.h"

#ifdef __cplusplus
extern "C" {
#endif

// 基本类型定义
typedef uint8_t esp_bd_addr_t[6];
// 使用 ESP-IDF 的 esp_ble_addr_type_t 定义

// 声明自定义事件基础
ESP_EVENT_DECLARE_BASE(APP_EVENTS);  // 使用 ESP-IDF 的事件系统宏

// 应用事件类型枚举
typedef enum {
    // WiFi事件
    APP_EVENT_WIFI_READY = 0,       // WiFi初始化完成
    APP_EVENT_WIFI_SCAN_DONE,       // WiFi扫描完成
    APP_EVENT_WIFI_CONNECTED,       // WiFi已连接
    APP_EVENT_WIFI_DISCONNECTED,    // WiFi已断开
    APP_EVENT_WIFI_GOT_IP,         // 获取到IP地址

    // NTP事件
    APP_EVENT_NTP_SYNC_START,      // NTP同步开始
    APP_EVENT_NTP_SYNC_SUCCESS,    // NTP同步成功
    APP_EVENT_NTP_SYNC_FAILED,     // NTP同步失败

    // WebSocket事件
    APP_EVENT_WS_CONNECTED,        // WebSocket已连接
    APP_EVENT_WS_DISCONNECTED,     // WebSocket已断开
    APP_EVENT_WS_DATA,            // 收到WebSocket数据
    APP_EVENT_WS_ERROR,           // WebSocket错误

    // BLE GATT事件
    APP_EVENT_BLE_READY,          // BLE初始化完成
    APP_EVENT_BLE_SCAN_START,     // BLE扫描开始
    APP_EVENT_BLE_SCAN_RESULT,    // BLE扫描结果
    APP_EVENT_BLE_SCAN_COMPLETE,  // BLE扫描完成
    APP_EVENT_BLE_CONNECTED,      // BLE已连接
    APP_EVENT_BLE_DISCONNECTED,   // BLE已断开
    APP_EVENT_BLE_MTU_UPDATED,    // BLE MTU已更新
    APP_EVENT_BLE_DATA,          // 收到BLE数据
    APP_EVENT_BLE_ERROR,         // BLE错误

    APP_EVENT_MAX                 // 用于标记事件数量
} app_event_t;

// WebSocket数据事件的数据结构
typedef struct {
    const void *data;    // 数据指针（只读）
    size_t data_len;     // 数据长度
    bool is_text;        // 是否是文本数据
} app_event_ws_data_t;

// BLE扫描结果事件的数据结构
// typedef struct {
//     esp_bd_addr_t bda;           // 蓝牙设备地址
//     esp_ble_addr_type_t addr_type; // 地址类型
//     int8_t rssi;                  // 信号强度
//     uint8_t *adv_data;           // 广播数据
//     size_t adv_data_len;         // 广播数据长度
// } app_event_ble_scan_result_t;

// BLE数据事件的数据结构
// typedef struct {
//     uint16_t handle;            // 特征值句柄
//     const uint8_t *data;        // 数据指针
//     size_t data_len;           // 数据长度
//     bool is_notify;            // 是否是通知数据
// } app_event_ble_data_t;

// BLE MTU更新事件的数据结构
// typedef struct {
//     uint16_t mtu;              // 新的MTU大小
// } app_event_ble_mtu_t;

// BLE错误事件的数据结构
// typedef struct {
//     esp_err_t error;           // 错误代码
//     const char *description;   // 错误描述
// } app_event_ble_error_t;

// 事件处理函数类型定义
typedef void (*app_event_handler_t)(void* handler_args, const char* base, int32_t id, void* event_data);

// 事件处理器注册函数声明
esp_err_t app_event_handler_register(const char* event_base, 
                                   int32_t event_id,
                                   app_event_handler_t event_handler,
                                   void* handler_arg);

#ifdef __cplusplus
}
#endif

#endif /* APP_EVENTS_H */