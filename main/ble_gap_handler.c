/****************************************************************************
*
* BLE GAP事件处理模块实现文件
* 
* 负责处理BLE GAP层的各种事件，包括扫描、连接等
*
****************************************************************************/

#include "ble_gap_handler.h"
#include "app_events.h"

esp_ble_gap_cb_param_t scan_rst;                    // 扫描结果参数

/**
 * GAP（Generic Access Profile）事件回调函数
 * 处理BLE GAP层的各种事件，包括扫描、连接等
 * 
 * @param event GAP事件类型
 * @param param 事件参数指针
 */
void esp_gap_cb(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param)
{
    uint8_t *service_data = NULL;               // 广告名称指针
    uint8_t service_data_len = 0;               // 广告名称长度
    uint16_t service_uuid = 0;
    esp_err_t err;                          // 错误代码

    switch(event){
    case ESP_GAP_BLE_SCAN_PARAM_SET_COMPLETE_EVT: {
        // 扫描参数设置完成事件
        if((err = param->scan_param_cmpl.status) != ESP_BT_STATUS_SUCCESS){
            ESP_LOGE(GATTC_TAG, "Scan param set failed: %s", esp_err_to_name(err));
            break;
        }
        // 开始扫描
        esp_ble_gap_start_scanning(SCAN_ALL_THE_TIME);
        break;
    }
    case ESP_GAP_BLE_SCAN_START_COMPLETE_EVT:
        // 扫描启动完成事件
        if ((err = param->scan_start_cmpl.status) != ESP_BT_STATUS_SUCCESS) {
            ESP_LOGE(GATTC_TAG, "Scan start failed: %s", esp_err_to_name(err));
            break;
        }
        ESP_LOGI(GATTC_TAG, "Scan start successfully");
        break;
        
    case ESP_GAP_BLE_SCAN_STOP_COMPLETE_EVT:
        // 扫描停止完成事件
        if ((err = param->scan_stop_cmpl.status) != ESP_BT_STATUS_SUCCESS) {
            ESP_LOGE(GATTC_TAG, "Scan stop failed: %s", esp_err_to_name(err));
            break;
        }
        ESP_LOGI(GATTC_TAG, "Scan stop successfully");
        
        // 如果尚未连接，则尝试连接到扫描到的设备
        if (is_connect == false) {
            ESP_LOGI("WEBSOCKET", "Connect to the websocket server");
            esp_event_post(APP_EVENTS, APP_EVENT_NTP_SYNC_SUCCESS, NULL, 0, portMAX_DELAY);
            ESP_LOGI(GATTC_TAG, "Connect to the remote device.");
            
            // 设置连接参数
            esp_ble_gatt_creat_conn_params_t creat_conn_params = {0};
            memcpy(&creat_conn_params.remote_bda, scan_rst.scan_rst.bda,ESP_BD_ADDR_LEN);
            creat_conn_params.remote_addr_type = scan_rst.scan_rst.ble_addr_type;
            creat_conn_params.own_addr_type = BLE_ADDR_TYPE_PUBLIC;
            creat_conn_params.is_direct = true;     // 直接连接
            creat_conn_params.is_aux = false;       // 不使用辅助广告
            creat_conn_params.phy_mask = 0x0;       // PHY掩码
            
            // 创建增强连接
            esp_ble_gattc_enh_open(gl_profile_tab[PROFILE_APP_ID].gattc_if,
                                &creat_conn_params);
        }
        break;
        
    case ESP_GAP_BLE_SCAN_RESULT_EVT: {
        // 扫描结果事件
        esp_ble_gap_cb_param_t *scan_result = (esp_ble_gap_cb_param_t *)param;
        switch (scan_result->scan_rst.search_evt) {
        case ESP_GAP_SEARCH_INQ_RES_EVT:
            // 收到查询结果
            // esp_log_buffer_hex(GATTC_TAG, scan_result->scan_rst.bda, 6);    // 打印设备地址
            // ESP_LOGI(GATTC_TAG, "Searched Adv Data Len %d, Scan Response Len %d", 
            //          scan_result->scan_rst.adv_data_len, scan_result->scan_rst.scan_rsp_len);

            service_data = esp_ble_resolve_adv_data_by_type(scan_result->scan_rst.ble_adv,
                                                        scan_result->scan_rst.adv_data_len + scan_result->scan_rst.scan_rsp_len,
                                                        ESP_BLE_AD_TYPE_SERVICE_DATA,
                                                        &service_data_len);
            if (service_data != NULL && service_data_len >= 2) {
                service_uuid = (service_data[1] << 8) | service_data[0];
                if (service_uuid == ESP_GATT_REMOTE_SERVICE_UUID ) {
                    memcpy(&(scan_rst), scan_result, sizeof(esp_ble_gap_cb_param_t));
                    esp_ble_gap_stop_scanning();
                    //connect ot e8 1c 14 ef b2 94
                    //c2 6f 4f 6d 71 9f
                    // char ___connect_ble_device[6] = {0xc2, 0x6f, 0x4f, 0x6d, 0x71, 0x9f};
                    // if (scan_result->scan_rst.bda[0] == ___connect_ble_device[0] && 
                    //     scan_result->scan_rst.bda[1] == ___connect_ble_device[1] && 
                    //     scan_result->scan_rst.bda[2] == ___connect_ble_device[2] && 
                    //     scan_result->scan_rst.bda[3] == ___connect_ble_device[3] && 
                    //     scan_result->scan_rst.bda[4] == ___connect_ble_device[4] && 
                    //     scan_result->scan_rst.bda[5] == ___connect_ble_device[5] ) {
                    //     memcpy(&(scan_rst), scan_result, sizeof(esp_ble_gap_cb_param_t));
                    //     esp_ble_gap_stop_scanning();
                    // }
                }
            }
            break;
        case ESP_GAP_SEARCH_INQ_CMPL_EVT:
            // 查询完成事件
            break;
        default:
            break;
        }
        break;
    }
    case ESP_GAP_BLE_ADV_STOP_COMPLETE_EVT:
        // 广告停止完成事件
        if ((err = param->adv_stop_cmpl.status) != ESP_BT_STATUS_SUCCESS){
            ESP_LOGE(GATTC_TAG, "Adv stop failed: %s", esp_err_to_name(err));
        }else {
            ESP_LOGI(GATTC_TAG, "Stop adv successfully");
        }
        break;
    default:
        break;
    }
}