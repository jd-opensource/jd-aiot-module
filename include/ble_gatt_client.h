/****************************************************************************
*
* BLE GATT客户端事件处理模块头文件
* 
* 负责处理GATT客户端层的各种事件，包括连接、服务发现、特征值操作等
*
****************************************************************************/

#ifndef BLE_GATT_CLIENT_H
#define BLE_GATT_CLIENT_H

#include "ble_client_common.h"

/* GATT客户端事件处理函数声明 */
void esp_gattc_cb(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if, esp_ble_gattc_cb_param_t *param);
void gattc_profile_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if, esp_ble_gattc_cb_param_t *param);

/* 通知事件处理函数声明 */
void notify_event_handler(esp_ble_gattc_cb_param_t *p_data);

/* BLE客户端应用注册函数声明 */
void ble_client_appRegister(void);

#endif /* BLE_GATT_CLIENT_H */