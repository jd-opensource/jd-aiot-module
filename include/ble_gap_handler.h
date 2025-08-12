/****************************************************************************
*
* BLE GAP事件处理模块头文件
* 
* 负责处理BLE GAP层的各种事件，包括扫描、连接等
*
****************************************************************************/

#ifndef BLE_GAP_HANDLER_H
#define BLE_GAP_HANDLER_H

#include "ble_client_common.h"

/* GAP事件处理函数声明 */
void esp_gap_cb(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param);

#endif /* BLE_GAP_HANDLER_H */