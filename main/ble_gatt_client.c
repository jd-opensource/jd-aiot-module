/****************************************************************************
*
* BLE GATT客户端事件处理模块实现文件
* 
* 负责处理GATT客户端层的各种事件，包括连接、服务发现、特征值操作等
*
****************************************************************************/

#include "ble_gatt_client.h"
#include "ble_gap_handler.h"
#include "jd_voice.h"

uint16_t remote_conn_id = 0;                        // 远程连接ID
uint16_t remote_mtu_size = GATT_REMOTE_MTU_MAX;     // 远程MTU大小
uint16_t cmd = 0;                                   // 命令索引
uint16_t remote_srv_start_handle = 0;               // 远程服务起始句柄
uint16_t remote_srv_end_handle = 0;                 // 远程服务结束句柄
uint16_t remote_gattc_if = 0xff;                    // 远程GATT客户端接口
char *notify_value_p = NULL;                        // 通知值缓冲区指针
int notify_value_offset = 0;                        // 通知值偏移量
int notify_value_count = 0;                         // 通知值计数

extern RingbufHandle_t ring_buf;

/**
 * 服务UUID定义
 * 用于识别和连接到服务
 */
esp_bt_uuid_t remote_service_uuid = {
    .len  = ESP_UUID_LEN_16,                                // UUID长度为16位
    .uuid = {.uuid16 = ESP_GATT_REMOTE_SERVICE_UUID,},      // 设置UUID值
};



/**
 * BLE扫描参数配置
 * 定义了设备扫描的各种参数
 */
esp_ble_scan_params_t ble_scan_params = {
    .scan_type              = BLE_SCAN_TYPE_PASSIVE,        // 被动扫描类型（不发送扫描请求）
    .own_addr_type          = BLE_ADDR_TYPE_PUBLIC,         // 使用公共地址类型
    .scan_filter_policy     = BLE_SCAN_FILTER_ALLOW_ALL,    // 允许所有设备的广告
    .scan_interval          = 0x50,                         // 扫描间隔（0x50 * 0.625ms = 50ms）
    .scan_window            = 0x30,                         // 扫描窗口（0x30 * 0.625ms = 30ms）
    .scan_duplicate         = BLE_SCAN_DUPLICATE_ENABLE     // 启用重复扫描过滤
};

/**
 * 释放GATT客户端服务数据库资源
 * 重置所有连接相关的全局变量和释放动态分配的内存
 */
void free_gattc_srv_db(void)
{
    ESP_LOGI(GATTC_TAG, "Cleaning up GATT client service database...");
    
    is_connect = false;                     // 重置连接状态
    remote_gattc_if = 0xff;                 // 重置GATT客户端接口
    remote_conn_id = 0;                     // 重置连接ID
    remote_mtu_size = GATT_REMOTE_MTU_MAX;  // 重置MTU大小为默认值
    cmd = 0;                                // 重置命令索引
    remote_srv_start_handle = 0;            // 重置服务起始句柄
    remote_srv_end_handle = 0;              // 重置服务结束句柄
    notify_value_p = NULL;                  // 重置通知值指针
    notify_value_offset = 0;                // 重置通知值偏移量
    notify_value_count = 0;                 // 重置通知值计数
    
    // 释放数据库内存
    if(db){
        ESP_LOGI(GATTC_TAG, "Freeing GATT database memory");
        free(db);
        db = NULL;
    }
    db_count = 0;                           // 重置数据库元素计数
    
    ESP_LOGI(GATTC_TAG, "GATT client service database cleanup completed");
}

/**
 * 通知事件处理函数
 * 处理从远程设备接收到的通知或指示数据
 *
 * @param p_data 指向通知事件参数的指针
 */
void notify_event_handler(esp_ble_gattc_cb_param_t * p_data)
{
    uint16_t handle = p_data->notify.handle;
    uint16_t char_uuid = get_char_uuid_by_handle(handle);

    // 判断是通知还是指示
    if(p_data->notify.is_notify == true){
        ESP_LOGI(GATTC_TAG,"+NOTIFY:handle = 0x%04x, length = %d ", p_data->notify.handle, p_data->notify.value_len);
    }else{
        ESP_LOGI(GATTC_TAG,"+INDICATE:handle = 0x%04x, length = %d ", p_data->notify.handle, p_data->notify.value_len);
        return;
    }

    if (char_uuid == UUID_NOTIFY_CHAR_UUID) {
        voice_notify_prop_t voice_notify_data;
        voice_notify_data.len = p_data->notify.value[0] << 8 | p_data->notify.value[1];
        voice_notify_data.type = p_data->notify.value[2];
        if (voice_notify_data.type == VOICE_GATT_DATA_REPORT) {
            uint8_t adpcm_data[VOICE_GATT_DATA_LEN] = {0};
            memcpy(adpcm_data, p_data->notify.value+3, VOICE_GATT_DATA_LEN);
            BaseType_t result = xRingbufferSend(ring_buf, adpcm_data, VOICE_GATT_DATA_LEN, pdMS_TO_TICKS(1000));
            if (result != pdTRUE) {
                ESP_LOGE(GATTC_TAG, "Failed to write to ring buffer Timeout");
            }
        } else if (voice_notify_data.type == VOICE_GATT_END_REPORT) {
            audio_message_t *am = audio_message_get();
            size_t item_size;
            while (1) {
                if (xRingbufferReceive(ring_buf, &item_size, 0) == NULL) {
                    audio_finish_event_send(am);
                    break;
                } else {
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
            }
        }
        
    }
}

/**
 * GATT客户端事件回调函数
 * 处理GATT客户端层的各种事件
 * 
 * @param event GATT客户端事件类型
 * @param gattc_if GATT客户端接口
 * @param param 事件参数指针
 */
void esp_gattc_cb(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if, esp_ble_gattc_cb_param_t *param)
{
    // ESP_LOGI(GATTC_TAG, "EVT %d, gattc if %d", event, gattc_if);

    /* 如果是注册事件，为每个配置文件存储gattc_if */
    if (event == ESP_GATTC_REG_EVT) {
        if (param->reg.status == ESP_GATT_OK) {
            gl_profile_tab[param->reg.app_id].gattc_if = gattc_if;
        } else {
            ESP_LOGI(GATTC_TAG, "Reg app failed, app_id %04x, status %d", param->reg.app_id, param->reg.status);
            return;
        }
    }
    
    /* 
     * 如果gattc_if等于配置文件A，调用配置文件A的回调处理函数
     * 这里调用每个配置文件的回调函数
     */
    do {
        int idx;
        for (idx = 0; idx < PROFILE_NUM; idx++) {
            if (gattc_if == ESP_GATT_IF_NONE || /* ESP_GATT_IF_NONE表示不指定特定的gatt_if，需要调用每个配置文件的回调函数 */
                    gattc_if == gl_profile_tab[idx].gattc_if) {
                if (gl_profile_tab[idx].gattc_cb) {
                    gl_profile_tab[idx].gattc_cb(event, gattc_if, param);
                }
            }
        }
    } while (0);
}

/**
 * GATT客户端配置文件事件处理函数
 * 处理特定配置文件的GATT客户端事件
 * 
 * @param event GATT客户端事件类型
 * @param gattc_if GATT客户端接口
 * @param param 事件参数指针
 */
void gattc_profile_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if, esp_ble_gattc_cb_param_t *param)
{
    esp_ble_gattc_cb_param_t *p_data = (esp_ble_gattc_cb_param_t *)param;

    switch (event) {
    case ESP_GATTC_REG_EVT:
        // GATT客户端注册事件
        ESP_LOGI(GATTC_TAG, "REG EVT, set scan params");
        esp_ble_gap_set_scan_params(&ble_scan_params);      // 设置扫描参数
        break;
        
    case ESP_GATTC_CONNECT_EVT:
        // GATT客户端连接事件
        ESP_LOGI(GATTC_TAG, "ESP_GATTC_CONNECT_EVT: conn_id=%d, gatt_if = %d", remote_conn_id, gattc_if);
        ESP_LOGI(GATTC_TAG, "REMOTE BDA:");
        esp_log_buffer_hex(GATTC_TAG, p_data->connect.remote_bda, sizeof(esp_bd_addr_t));

        // esp_ble_gap_set_preferred_phy();
        
        // 保存连接信息
        remote_gattc_if = gattc_if;
        is_connect = true;
        remote_conn_id = p_data->connect.conn_id;
        memcpy(gl_profile_tab[PROFILE_APP_ID].remote_bda, p_data->connect.remote_bda, sizeof(esp_bd_addr_t));
        
        esp_ble_gattc_search_service(remote_gattc_if, remote_conn_id, &remote_service_uuid);
        break;
        
    case ESP_GATTC_DISCONNECT_EVT:
        // GATT客户端断开连接事件
        ESP_LOGI(GATTC_TAG, "disconnect");
        free_gattc_srv_db();                                // 清理资源
        esp_ble_gap_start_scanning(SCAN_ALL_THE_TIME);      // 重新开始扫描
        break;
        
    case ESP_GATTC_SEARCH_RES_EVT:
        // 服务搜索结果事件
        ESP_LOGI(GATTC_TAG, "ESP_GATTC_SEARCH_RES_EVT: start_handle = %d, end_handle = %d, UUID:0x%04x",
                 p_data->search_res.start_handle,p_data->search_res.end_handle,p_data->search_res.srvc_id.uuid.uuid.uuid16);
        
        // 保存服务句柄范围
        remote_srv_start_handle = p_data->search_res.start_handle;
        remote_srv_end_handle = p_data->search_res.end_handle;
        break;
        
    case ESP_GATTC_SEARCH_CMPL_EVT:
        // 服务搜索完成事件
        ESP_LOGI(GATTC_TAG, "SEARCH_CMPL: conn_id = %x, status %d", remote_conn_id, p_data->search_cmpl.status);
        
        if (p_data->search_cmpl.status != ESP_GATT_OK) {
            ESP_LOGE(GATTC_TAG, "Service search failed with status %d", p_data->search_cmpl.status);
            break;
        }
        
        // 获取GATT数据库以便后续的UUID查找
        uint16_t count = 0;
        esp_gatt_status_t status = esp_ble_gattc_get_attr_count(gattc_if,
                                                               remote_conn_id,
                                                               ESP_GATT_DB_ALL,
                                                               remote_srv_start_handle,
                                                               remote_srv_end_handle,
                                                               INVALID_HANDLE,
                                                               &count);
        if (status != ESP_GATT_OK) {
            ESP_LOGE(GATTC_TAG, "esp_ble_gattc_get_attr_count error, status = %d", status);
            break;
        }
        
        if (count > 0) {
            // 分配内存存储GATT数据库
            db = (esp_gattc_db_elem_t *)malloc(count * sizeof(esp_gattc_db_elem_t));
            if (!db) {
                ESP_LOGE(GATTC_TAG, "malloc failed, GATT database could not be allocated!");
                break;
            }
            
            // 获取所有GATT数据库元素
            status = esp_ble_gattc_get_db(gattc_if, remote_conn_id, remote_srv_start_handle, remote_srv_end_handle, db, &count);
            if (status != ESP_GATT_OK) {
                ESP_LOGE(GATTC_TAG, "esp_ble_gattc_get_db error, status = %d", status);
                free(db);
                db = NULL;
                break;
            }
            
            // 保存数据库元素个数
            db_count = count;
            ESP_LOGI(GATTC_TAG, "GATT database loaded successfully, total elements: %d", db_count);
            
            // 打印GATT数据库信息以便调试
            for (int i = 0; i < db_count; i++) {
                esp_gattc_db_elem_t *db_elem = &db[i];
                if (db_elem->type == ESP_GATT_DB_CHARACTERISTIC) {
                    ESP_LOGI(GATTC_TAG, "Characteristic found - Handle: 0x%04x, UUID: 0x%04x, Properties: 0x%02x",
                             db_elem->attribute_handle,
                             db_elem->uuid.uuid.uuid16,
                             db_elem->properties);
                    if (db_elem->uuid.uuid.uuid16 == UUID_NOTIFY_CHAR_UUID) {
                        ESP_LOGI(GATTC_TAG, "Found UUID 0x0002 characteristic, registering for notifications...");
                        
                        // 验证CCCD是否存在
                        uint16_t cccd_handle = find_cccd_handle(db_elem->attribute_handle);
                        if (cccd_handle == 0) {
                            ESP_LOGE(GATTC_TAG, "No CCCD found for characteristic 0x%04x, cannot enable notifications",
                                     db_elem->attribute_handle);
                            continue;
                        } 
                        // 保存当前特征值的索引，供后续使用
                        cmd = i; 
                        esp_ble_gattc_register_for_notify(gattc_if, gl_profile_tab[PROFILE_APP_ID].remote_bda, db_elem->attribute_handle);
                    }
                }
            }
        }
        // 发送MTU请求以协商最大传输单元
        esp_ble_gattc_send_mtu_req(gattc_if, remote_conn_id);
        break;
        
    case ESP_GATTC_REG_FOR_NOTIFY_EVT: {
        // 注册通知事件
        ESP_LOGI(GATTC_TAG,"Index = %d,status = %d,handle = %d",cmd, p_data->reg_for_notify.status, p_data->reg_for_notify.handle);
        if(p_data->reg_for_notify.status != ESP_GATT_OK){
            ESP_LOGE(GATTC_TAG, "ESP_GATTC_REG_FOR_NOTIFY_EVT, status = %d", p_data->reg_for_notify.status);
            break;
        }
        
        // 添加调试日志验证诊断
        ESP_LOGI(GATTC_TAG, "=== CCCD Write Debug Info ===");
        ESP_LOGI(GATTC_TAG, "Registered handle: 0x%04x", p_data->reg_for_notify.handle);
        
        // 使用改进的CCCD查找函数
        uint16_t cccd_handle = find_cccd_handle(p_data->reg_for_notify.handle);
        if (cccd_handle == 0) {
            ESP_LOGE(GATTC_TAG, "Failed to find CCCD for characteristic handle 0x%04x", p_data->reg_for_notify.handle);
            break;
        }
        
        // 启用通知
        uint16_t notify_en = 1;
        ESP_LOGI(GATTC_TAG, "Writing CCCD: handle=0x%04x, value=0x%04x", cccd_handle, notify_en);
        
        esp_err_t write_ret = esp_ble_gattc_write_char_descr(
                remote_gattc_if,
                remote_conn_id,
                cccd_handle,                            // 使用查找到的CCCD句柄
                sizeof(notify_en),
                (uint8_t *)&notify_en,
                ESP_GATT_WRITE_TYPE_RSP,                // 需要响应的写入
                ESP_GATT_AUTH_REQ_NONE);                // 无需认证
        
        if (write_ret != ESP_OK) {
            ESP_LOGE(GATTC_TAG, "esp_ble_gattc_write_char_descr failed: %s", esp_err_to_name(write_ret));
        } else {
            ESP_LOGI(GATTC_TAG, "CCCD write request sent successfully");
        }
        break;
    }
    case ESP_GATTC_NOTIFY_EVT:
        // 通知事件
        notify_event_handler(p_data);               // 调用通知事件处理函数
        break;
        
    case ESP_GATTC_READ_CHAR_EVT:
        // 读取特征值事件
        ESP_LOGI(GATTC_TAG,"ESP_GATTC_READ_CHAR_EVT");
        break;
        
    case ESP_GATTC_WRITE_CHAR_EVT:
        // 写入特征值事件
        ESP_LOGI(GATTC_TAG,"ESP_GATTC_WRITE_CHAR_EVT:status = %d,handle = %d", param->write.status, param->write.handle);
        if(param->write.status != ESP_GATT_OK){
            ESP_LOGE(GATTC_TAG, "ESP_GATTC_WRITE_CHAR_EVT, error status = %d", p_data->write.status);
            break;
        }
        break;
        
    case ESP_GATTC_PREP_WRITE_EVT:
        // 准备写入事件（用于长特征值写入）
        break;
        
    case ESP_GATTC_EXEC_EVT:
        // 执行写入事件
        break;
        
    case ESP_GATTC_WRITE_DESCR_EVT:
        // 写入描述符事件
        ESP_LOGI(GATTC_TAG,"ESP_GATTC_WRITE_DESCR_EVT: status =%d,handle = %d", p_data->write.status, p_data->write.handle);
        if(p_data->write.status != ESP_GATT_OK){
            ESP_LOGE(GATTC_TAG, "ESP_GATTC_WRITE_DESCR_EVT, error status = %d", p_data->write.status);
            break;
        }
        break;
        
    case ESP_GATTC_CFG_MTU_EVT:
        // MTU配置事件
        if(p_data->cfg_mtu.status != ESP_OK){
            break;
        }
        ESP_LOGI(GATTC_TAG,"+MTU:%d", p_data->cfg_mtu.mtu);
        remote_mtu_size = p_data->cfg_mtu.mtu;      // 保存协商后的MTU大小
        break;
        
    case ESP_GATTC_SRVC_CHG_EVT:
        // 服务变更事件
        break;
        
    default:
        break;
    }
}

/**
 * BLE客户端应用注册函数
 * 初始化并注册BLE客户端应用
 */
void ble_client_appRegister(void)
{
    esp_err_t status;
    char err_msg[20];

    ESP_LOGI(GATTC_TAG, "register callback");

    // 设置配置文件回调函数
    gl_profile_tab[PROFILE_APP_ID].gattc_cb = gattc_profile_event_handler;

    // 向GAP模块注册扫描回调函数
    if ((status = esp_ble_gap_register_callback(esp_gap_cb)) != ESP_OK) {
        ESP_LOGE(GATTC_TAG, "gap register error: %s", esp_err_to_name_r(status, err_msg, sizeof(err_msg)));
        return;
    }
    
    // 向GATTC模块注册回调函数
    if ((status = esp_ble_gattc_register_callback(esp_gattc_cb)) != ESP_OK) {
        ESP_LOGE(GATTC_TAG, "gattc register error: %s", esp_err_to_name_r(status, err_msg, sizeof(err_msg)));
        return;
    }
    
    // 注册GATT客户端应用
    esp_ble_gattc_app_register(PROFILE_APP_ID);

    // 设置本地MTU大小
    esp_err_t local_mtu_ret = esp_ble_gatt_set_local_mtu(GATT_REMOTE_MTU_MAX);
    if (local_mtu_ret){
        ESP_LOGE(GATTC_TAG, "set local  MTU failed: %s", esp_err_to_name_r(local_mtu_ret, err_msg, sizeof(err_msg)));
    }
}