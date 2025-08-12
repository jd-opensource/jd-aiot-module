/**
 * @file gatt_client.h
 * @brief GATT客户端接口声明
 * 
 * 该文件包含了GATT客户端的公共接口声明，包括初始化、任务创建等功能。
 */

#ifndef _GATT_CLIENT_H_
#define _GATT_CLIENT_H_

#include <stdint.h>
#include <stdbool.h>
#include "esp_bt.h"
#include "esp_gap_ble_api.h"
#include "esp_gattc_api.h"
#include "esp_gatt_defs.h"
#include "esp_gatt_common_api.h"

/* GATT客户端相关宏定义 */
// #define GATTC_TAG                       "GATTC_DEMO"
// #define PROFILE_NUM                     1
// #define PROFILE_APP_ID                  0
// #define ESP_GATT_REMOTE_SERVICE_UUID    0xFE70
// #define UUID_WRITE_CHAR_UUID           0x0001
// #define UUID_NOTIFY_CHAR_UUID          0x0002
// #define INVALID_HANDLE                 0
// #define GATT_REMOTE_MTU_MAX           247
// #define RING_BUF_SIZE                 2000

// /**
//  * @brief GATT客户端配置文件结构体
//  */
// struct gattc_profile_inst {
//     esp_gattc_cb_t gattc_cb;       /**< GATT客户端回调函数 */
//     uint16_t gattc_if;             /**< GATT接口 */
//     uint16_t app_id;               /**< 应用ID */
//     uint16_t conn_id;              /**< 连接ID */
//     uint16_t service_start_handle; /**< 服务起始句柄 */
//     uint16_t service_end_handle;   /**< 服务结束句柄 */
//     uint16_t char_handle;          /**< 特征句柄 */
//     esp_bd_addr_t remote_bda;      /**< 远程设备地址 */
// };

/**
 * @brief 初始化BLE GATT客户端
 * 
 * 该函数完成BLE GATT客户端的初始化工作，包括：
 * - 初始化蓝牙控制器
 * - 启用BLE模式
 * - 初始化并启用Bluedroid
 * - 注册事件处理函数
 * 
 * @return ESP_OK 初始化成功
 * @return 负数 初始化失败，返回错误码
 */
int ble_gatt_init(void);

/**
 * @brief 启动BLE GATT客户端任务
 * 
 * 该函数创建并启动BLE GATT客户端相关任务，包括：
 * - 初始化音频解码器
 * - 创建环形缓冲区
 * - 创建音频处理任务
 * - 开始BLE扫描
 */
void ble_gatt_task(void);

#endif /* _GATT_CLIENT_H_ */