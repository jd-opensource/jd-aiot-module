
#ifndef __ACIGA_DEVICE_MODEL_H__
#define __ACIGA_DEVICE_MODEL_H__

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef USER_CONFIG_HEADER
#include USER_CONFIG_HEADER
#endif // USER_CONFIG_HEADER

#ifndef __WEAK
#define __WEAK __attribute__((weak))
#endif

enum ACIGA_ERROR_CODE {
    ACIGA_ERROR_CODE_SUCCESS,     // 操作已成功完成
    ACIGA_ERROR_CODE_EIO = 5,     // 应用层处理出错
    ACIGA_ERROR_CODE_EINVAL = 22, // 请求参数无效(siid/piid/aiid/eiid不存在)
    ACIGA_ERROR_CODE_ENOSPC = 27, // 存储空间不足
    ACIGA_ERROR_CODE_ENOMSG = 42, // 无法识别的消息类型
    ACIGA_ERROR_CODE_ETIME = 62,  // 未收到应答，超时
};

enum {
    ACIGA_DEV_MODEL_CMD_ACK = 0,
    ACIGA_DEV_MODEL_CMD_WRITE = 1,
    ACIGA_DEV_MODEL_CMD_READ = 2,
    ACIGA_DEV_MODEL_CMD_EVENT = 3,
    ACIGA_DEV_MODEL_CMD_PROPERTY_NOTIFY = 4,
    ACIGA_DEV_MODEL_CMD_READ_REPLY = 5,
    ACIGA_DEV_MODEL_CMD_ACTION_IN = 6,
    ACIGA_DEV_MODEL_CMD_ACTION_OUT = 7,
    ACIGA_DEV_MODEL_CMD_OTA_START = 8,
    ACIGA_DEV_MODEL_CMD_OTA_DATA = 9,
    ACIGA_DEV_MODEL_CMD_OTA_STOP = 10,
    ACIGA_DEV_MODEL_CMD_OTA_ACK = 11,
    ACIGA_DEV_MODEL_CMD_RESET = 12,
    ACIGA_DEV_MODEL_CMD_TIME_SYNC_REQ = 13,
    ACIGA_DEV_MODEL_CMD_TIME_SYNC_RSP = 14,
    ACIGA_DEV_MODEL_CMD_HEARTBEAT = 15, // node->gateway, no need to ack
    ACIGA_DEV_MODEL_CMD_PROVISION_DATA = 16,
    ACIGA_DEV_MODEL_CMD_WIFI_CONFIGURE = 17,
    ACIGA_DEV_MODEL_CMD_GROUP_ADD = 18,
    ACIGA_DEV_MODEL_CMD_GROUP_DEL = 19,
    ACIGA_DEV_MODEL_CMD_GROUP_GET = 20,
    ACIGA_DEV_MODEL_CMD_GROUP_REPORT = 21,
    ACIGA_DEV_MODEL_CMD_RELAY_SET = 22,
    ACIGA_DEV_MODEL_CMD_RELAY_GET = 23,
    ACIGA_DEV_MODEL_CMD_RELAY_REPORT = 24,
    ACIGA_DEV_MODEL_CMD_FACTORY_TEST_CMD = 25,
    ACIGA_DEV_MODEL_CMD_FACTORY_TEST_STATUS = 26,
    ACIGA_DEV_MODEL_CMD_SCENE_CONFIGURE = 27,
    ACIGA_DEV_MODEL_CMD_SCENE_CONFIGURE_RESPONSE = 28,
    ACIGA_DEV_MODEL_CMD_CLOSE_GATT_CONNECTION = 29,
    ACIGA_DEV_MODEL_CMD_MIGRATION_RESULT = 30,
    // ACIGA_DEV_MODEL_CMD_LIGHTWEIGHT_MODEL = 31,   //YE ADD
    // ACIGA_DEV_MODEL_CMD_EVENT2 = 32, //YE ADD
    ACIGA_DEV_MODEL_CMD_WIFI_UPDATE = 0x21,
    ACIGA_DEV_MODEL_CMD_WIFI_STATUS_GET,
    ACIGA_DEV_MODEL_CMD_WIFI_STATUS_REPORT,
    ACIGA_DEV_MODEL_CMD_PROVISION_DATA_UPDATE,
    ACIGA_DEV_MODEL_CMD_CONFIGURE_STATUS_GET,
    ACIGA_DEV_MODEL_CMD_CONFIGURE_STATUS,
    JD_DEV_MODEL_CMD_WIFI_LIST_GET = 0x28,
    JD_DEV_MODEL_CMD_WIFI_LIST = 0x29,
    ACIGA_DEV_MODEL_CMD_TRANSPARENT_DATA = 0x80,
    ACIGA_DEV_MODEL_CMD_UNKNOWN = 0xff,
};

typedef struct aciga_property_data {
    uint8_t piid;
    uint8_t len;
    uint8_t *value;
} aciga_property_data_t;

typedef struct aciga_service_data {
    uint8_t siid;
    uint8_t n_piid;
    aciga_property_data_t *props;
} aciga_service_data_t;

typedef struct aciga_service_read_param {
    uint8_t siid;
    uint8_t n_piid;
    uint8_t *piids;
} aciga_service_read_param_t;

enum {
    ACIGA_PEER_DEVICE_TYPE_BLE,
    ACIGA_PEER_DEVICE_TYPE_BLE_MESH,
    ACIGA_PEER_DEVICE_TYPE_ZIGBEE,
    ACIGA_PEER_DEVICE_TYPE_ZIGBEE_485,
};

typedef struct aciga_peer_device {
    uint16_t type;
    union {
        struct {
            uint16_t addr;
        } mesh;

        struct {
            uint16_t conn_id;
        } gatt;

        struct {
            uint16_t addr;
            uint8_t trans_type;
            uint8_t did[32];
        } zigbee;
    };
} aciga_peer_device_t;


typedef int (*aciga_dev_model_send_cb)(aciga_peer_device_t *dst, const uint8_t *buf, size_t len);
typedef bool (*is_unicast_addr_cb)(aciga_peer_device_t *dst);

typedef struct aciga_dev_model_common_cbs {
    aciga_dev_model_send_cb send;
    is_unicast_addr_cb unicast_cb;
} aciga_dev_model_common_cbs_t;

void aciga_dev_model_recv(aciga_peer_device_t *src, aciga_peer_device_t *dst, const uint8_t *msg, size_t len);

#endif
