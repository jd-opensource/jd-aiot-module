/****************************************************************************
*
* BLE客户端全局变量和公共函数实现文件
* 
* 包含所有模块共用的全局变量定义和公共函数实现
*
****************************************************************************/

#include "ble_client_common.h"

/* 全局变量定义 */
struct gattc_profile_inst gl_profile_tab[PROFILE_NUM] = {
    [PROFILE_APP_ID] = {
        .gattc_cb = NULL,                           // 将在gatt_client模块中设置
        .gattc_if = ESP_GATT_IF_NONE,              // 初始化时设为ESP_GATT_IF_NONE，表示尚未获取gatt_if
    },
};

bool is_connect = false;                            // 连接状态标志

esp_gattc_db_elem_t *db = NULL;                     // GATT数据库元素指针
uint16_t db_count = 0;                              // GATT数据库元素个数

/**
 * 根据特征句柄查找对应的UUID
 *
 * @param handle 特征句柄
 * @return 特征的UUID，如果未找到返回0
 */
uint16_t get_char_uuid_by_handle(uint16_t handle)
{
    if (db == NULL || db_count == 0) {
        ESP_LOGE(GATTC_TAG, "Database is NULL or empty, cannot lookup UUID for handle 0x%04x", handle);
        return 0;
    }
    
    // 遍历数据库查找对应句柄的UUID
    // 注意：notify事件中的handle可能是特征值handle，需要查找对应的特征声明
    for (int i = 0; i < db_count; i++) {
        if (db[i].type == ESP_GATT_DB_CHARACTERISTIC) {
            // 检查特征声明句柄
            if (db[i].attribute_handle == handle) {
                uint16_t uuid = db[i].uuid.uuid.uuid16;
                ESP_LOGD(GATTC_TAG, "Found UUID 0x%04x for characteristic handle 0x%04x", uuid, handle);
                return uuid;
            }
            
            // 检查特征值句柄（通常是特征声明句柄+1）
            if ((db[i].attribute_handle + 1) == handle) {
                uint16_t uuid = db[i].uuid.uuid.uuid16;
                ESP_LOGD(GATTC_TAG, "Found UUID 0x%04x for value handle 0x%04x (char handle 0x%04x)",
                         uuid, handle, db[i].attribute_handle);
                return uuid;
            }
        }
    }
    
    ESP_LOGW(GATTC_TAG, "UUID not found for handle 0x%04x", handle);
    return 0;
}

/**
 * 查找特征值对应的客户端特征配置描述符(CCCD)句柄
 *
 * @param char_handle 特征值句柄
 * @return CCCD句柄，如果未找到返回0
 */
uint16_t find_cccd_handle(uint16_t char_handle)
{
    if (db == NULL || db_count == 0) {
        ESP_LOGE(GATTC_TAG, "Database is NULL or empty, cannot find CCCD for handle 0x%04x", char_handle);
        return 0;
    }
    
    // 遍历数据库查找特征值
    for (int i = 0; i < db_count; i++) {
        if (db[i].attribute_handle == char_handle && db[i].type == ESP_GATT_DB_CHARACTERISTIC) {
            // 检查特征值是否支持通知
            if (!(db[i].properties & ESP_GATT_CHAR_PROP_BIT_NOTIFY)) {
                ESP_LOGW(GATTC_TAG, "Characteristic 0x%04x does not support notifications", char_handle);
                return 0;
            }
            
            // 查找后续的描述符
            for (int j = i + 1; j < db_count; j++) {
                if (db[j].type == ESP_GATT_DB_DESCRIPTOR) {
                    if (db[j].uuid.uuid.uuid16 == ESP_GATT_UUID_CHAR_CLIENT_CONFIG) {
                        return db[j].attribute_handle;
                    }
                } else if (db[j].type == ESP_GATT_DB_CHARACTERISTIC) {
                    // 遇到下一个特征值，停止搜索
                    break;
                }
            }
            break;
        }
    }
    
    ESP_LOGE(GATTC_TAG, "CCCD not found for characteristic handle 0x%04x", char_handle);
    return 0;
}

