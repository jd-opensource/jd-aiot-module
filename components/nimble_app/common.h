/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __JD_DEVICE_MODEL_H__
#define __JD_DEVICE_MODEL_H__

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef USER_CONFIG_HEADER
#include USER_CONFIG_HEADER
#endif // USER_CONFIG_HEADER

#ifndef __WEAK
#define __WEAK __attribute__((weak))
#endif

enum JD_ERROR_CODE {
    JD_ERROR_CODE_SUCCESS,     // 操作已成功完成
    JD_ERROR_CODE_EIO = 5,     // 应用层处理出错
    JD_ERROR_CODE_EINVAL = 22, // 请求参数无效(siid/piid/aiid/eiid不存在)
    JD_ERROR_CODE_ENOSPC = 27, // 存储空间不足
    JD_ERROR_CODE_ENOMSG = 42, // 无法识别的消息类型
    JD_ERROR_CODE_ETIME = 62,  // 未收到应答，超时
};

enum {
    JD_DEV_MODEL_CMD_ACK = 0,
    JD_DEV_MODEL_CMD_WRITE = 1,
    JD_DEV_MODEL_CMD_READ = 2,
    JD_DEV_MODEL_CMD_EVENT = 3,
    JD_DEV_MODEL_CMD_PROPERTY_NOTIFY = 4,
    JD_DEV_MODEL_CMD_READ_REPLY = 5,
    JD_DEV_MODEL_CMD_ACTION_IN = 6,
    JD_DEV_MODEL_CMD_ACTION_OUT = 7,
    JD_DEV_MODEL_CMD_OTA_START = 8,
    JD_DEV_MODEL_CMD_OTA_DATA = 9,
    JD_DEV_MODEL_CMD_OTA_STOP = 10,
    JD_DEV_MODEL_CMD_OTA_ACK = 11,
    JD_DEV_MODEL_CMD_RESET = 12,
    JD_DEV_MODEL_CMD_TIME_SYNC_REQ = 13,
    JD_DEV_MODEL_CMD_TIME_SYNC_RSP = 14,
    JD_DEV_MODEL_CMD_HEARTBEAT = 15, // node->gateway, no need to ack
    JD_DEV_MODEL_CMD_PROVISION_DATA = 16,
    JD_DEV_MODEL_CMD_WIFI_CONFIGURE = 17,
    JD_DEV_MODEL_CMD_GROUP_ADD = 18,
    JD_DEV_MODEL_CMD_GROUP_DEL = 19,
    JD_DEV_MODEL_CMD_GROUP_GET = 20,
    JD_DEV_MODEL_CMD_GROUP_REPORT = 21,
    JD_DEV_MODEL_CMD_RELAY_SET = 22,
    JD_DEV_MODEL_CMD_RELAY_GET = 23,
    JD_DEV_MODEL_CMD_RELAY_REPORT = 24,
    JD_DEV_MODEL_CMD_FACTORY_TEST_CMD = 25,
    JD_DEV_MODEL_CMD_FACTORY_TEST_STATUS = 26,
    JD_DEV_MODEL_CMD_SCENE_CONFIGURE = 27,
    JD_DEV_MODEL_CMD_SCENE_CONFIGURE_RESPONSE = 28,
    JD_DEV_MODEL_CMD_CLOSE_GATT_CONNECTION = 29,
    JD_DEV_MODEL_CMD_MIGRATION_RESULT = 30,
    // JD_DEV_MODEL_CMD_LIGHTWEIGHT_MODEL = 31,   //YE ADD
    // JD_DEV_MODEL_CMD_EVENT2 = 32, //YE ADD
    JD_DEV_MODEL_CMD_WIFI_UPDATE = 0x21,
    JD_DEV_MODEL_CMD_WIFI_STATUS_GET,
    JD_DEV_MODEL_CMD_WIFI_STATUS_REPORT,
    JD_DEV_MODEL_CMD_PROVISION_DATA_UPDATE,
    JD_DEV_MODEL_CMD_CONFIGURE_STATUS_GET,
    JD_DEV_MODEL_CMD_CONFIGURE_STATUS,
    JD_DEV_MODEL_CMD_WIFI_LIST_GET = 0x28,
    JD_DEV_MODEL_CMD_WIFI_LIST = 0x29,
    JD_DEV_MODEL_CMD_TRANSPARENT_DATA = 0x80,
    JD_DEV_MODEL_CMD_UNKNOWN = 0xff,
};

typedef struct jd_property_data {
    uint8_t piid;
    uint8_t len;
    uint8_t *value;
} jd_property_data_t;

typedef struct jd_service_data {
    uint8_t siid;
    uint8_t n_piid;
    jd_property_data_t *props;
} jd_service_data_t;

typedef struct jd_service_read_param {
    uint8_t siid;
    uint8_t n_piid;
    uint8_t *piids;
} jd_service_read_param_t;

enum {
    JD_PEER_DEVICE_TYPE_BLE,
    JD_PEER_DEVICE_TYPE_BLE_MESH,
    JD_PEER_DEVICE_TYPE_ZIGBEE,
    JD_PEER_DEVICE_TYPE_ZIGBEE_485,
};

typedef struct jd_peer_device {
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
} jd_peer_device_t;


typedef int (*jd_dev_model_send_cb)(jd_peer_device_t *dst, const uint8_t *buf, size_t len);
typedef bool (*is_unicast_addr_cb)(jd_peer_device_t *dst);

typedef struct jd_dev_model_common_cbs {
    jd_dev_model_send_cb send;
    is_unicast_addr_cb unicast_cb;
} jd_dev_model_common_cbs_t;

void jd_dev_model_recv(jd_peer_device_t *src, jd_peer_device_t *dst, const uint8_t *msg, size_t len);

#endif
