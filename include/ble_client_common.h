/****************************************************************************
*
* BLE客户端公共定义头文件
* 
* 包含所有模块共用的宏定义、结构体定义、全局变量声明等
*
****************************************************************************/

#ifndef BLE_CLIENT_COMMON_H
#define BLE_CLIENT_COMMON_H

#include <stdint.h>
#include <string.h>
#include <stdbool.h>
#include <stdio.h>

#include "esp_bt.h"
#include "nvs_flash.h"
#include "esp_bt_device.h"
#include "esp_gap_ble_api.h"
#include "esp_gattc_api.h"
#include "esp_gatt_defs.h"
#include "esp_bt_main.h"
#include "esp_system.h"
#include "esp_gatt_common_api.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/ringbuf.h"


/* 宏定义 */
#define GATTC_TAG                       "GATTC_DEMO"            // 日志标签
#define PROFILE_NUM                     1                       // 支持的GATT配置文件数量
#define PROFILE_APP_ID                  0                       // 应用程序ID
#define BT_BD_ADDR_STR                  "%02x:%02x:%02x:%02x:%02x:%02x"  // 蓝牙地址格式化字符串
#define BT_BD_ADDR_HEX(addr)            addr[0],addr[1],addr[2],addr[3],addr[4],addr[5]  // 蓝牙地址十六进制展开
#define ESP_GATT_REMOTE_SERVICE_UUID    0xFE70                  // 服务的UUID
#define SCAN_ALL_THE_TIME               0                       // 持续扫描时间设置
#define GATT_REMOTE_MTU_MAX             247                     // 远程GATT最大MTU大小

#define UUID_WRITE_CHAR_UUID            0x0001
#define UUID_NOTIFY_CHAR_UUID           0x0002
#define INVALID_HANDLE                  0                       // 无效句柄定义

#define RING_BUF_SIZE                   16000
#define TOTAL_SAMPLES                   500
#define VOICE_GATT_DATA_LEN             200

#define VOICE_GATT_END_DATA             "audio finish"
#define VOICE_GATT_END_DATA_LEN         12

/**
 * GATT客户端配置文件实例结构体
 * 用于管理单个GATT配置文件的所有相关信息
 */
struct gattc_profile_inst {
    esp_gattc_cb_t gattc_cb;            // GATT客户端回调函数指针
    uint16_t gattc_if;                  // GATT客户端接口ID
    uint16_t app_id;                    // 应用程序ID
    uint16_t conn_id;                   // 连接ID
    uint16_t service_start_handle;      // 服务起始句柄
    uint16_t service_end_handle;        // 服务结束句柄
    uint16_t char_handle;               // 特征值句柄
    esp_bd_addr_t remote_bda;           // 远程设备蓝牙地址
};

/* 全局变量声明 */
extern struct gattc_profile_inst gl_profile_tab[PROFILE_NUM];
extern bool is_connect;

extern esp_gattc_db_elem_t *db;
extern uint16_t db_count;

/* 公共函数声明 */
uint16_t get_char_uuid_by_handle(uint16_t handle);
uint16_t find_cccd_handle(uint16_t char_handle);
void free_gattc_srv_db(void);

#endif /* BLE_CLIENT_COMMON_H */