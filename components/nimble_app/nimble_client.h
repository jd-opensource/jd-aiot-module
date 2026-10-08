#ifndef NIMBLE_CLIENT_H
#define NIMBLE_CLIENT_H

#include <stdint.h>
#include <stdbool.h>
#include "host/ble_hs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GATT_REMOTE_MTU_MAX             247                     // 远程GATT最大MTU大小

#define NIMBLE_CLIENT_MAX_SCAN_HANDLERS   4                       // 最大可注册的扫描结果处理函数个数

/* ========== 数据结构定义 ========== */

/**
 * Client连接状态管理结构体
 */
typedef struct {
    uint16_t conn_handle;           /* 连接句柄 */
    uint16_t service_start_handle;  /* 服务起始句柄 */
    uint16_t service_end_handle;    /* 服务结束句柄 */
    uint16_t write_char_handle;     /* 写特征值句柄 */
    uint16_t notify_char_handle;    /* 通知特征值句柄 */
    uint16_t notify_desc_handle;    /* 通知描述符句柄 */
    bool service_discovered;        /* 服务发现完成标志 */
    bool chars_discovered;          /* 特征值发现完成标志 */
    bool notify_enabled;            /* 通知使能标志 */
} nimble_client_conn_state_t;

/**
 * Notify数据处理回调函数类型
 * @param conn_handle 连接句柄
 * @param char_handle 特征值句柄
 * @param data 接收到的数据
 * @param len 数据长度
 */
typedef void (*nimble_client_notify_cb_t)(uint16_t conn_handle, uint16_t char_handle, 
                                         const uint8_t *data, uint16_t len);
typedef void (*nimble_client_bind_success_cb_t)(const uint8_t *mac_addr);

/**
 * BLE扫描结果描述结构体
 */
typedef struct {
    ble_addr_t addr;               /* 广播设备地址 */
    const uint8_t *adv_data;       /* 原始广播数据（仅在回调期间有效，需要保存请拷贝） */
    uint8_t adv_len;               /* 广播数据长度 */
    int8_t rssi;                   /* 信号强度(dBm) */
    uint8_t event_type;            /* 广播事件类型（取值见 BLE_HCI_ADV_TYPE_xxx） */
} nimble_client_scan_result_t;

/**
 * 扫描结果处理动作
 */
typedef enum {
    NIMBLE_SCAN_IGNORE = 0,        /* 忽略该广播，交由后续处理函数判断 */
    NIMBLE_SCAN_CONNECT = 1,       /* 连接该设备 */
    NIMBLE_SCAN_CONNECT_BIND = 2,  /* 连接该设备并走绑定流程（连接后自动发送初始化包） */
} nimble_client_scan_action_t;

/**
 * 扫描结果处理回调函数类型
 * @param result 扫描到的广播结果
 * @return 对该设备的处理动作（见 nimble_client_scan_action_t）
 * @note 在NimBLE主机任务上下文中回调，不要阻塞；
 *       adv_data仅在回调期间有效，需要保存请自行拷贝
 */
typedef nimble_client_scan_action_t (*nimble_client_scan_cb_t)(const nimble_client_scan_result_t *result);
/* ========== 公共接口函数 ========== */

/**
 * 初始化NimBLE Client
 * @return 0成功，其他值失败
 */
int nimble_client_init(void);

/**
 * 反初始化NimBLE Client
 */
void nimble_client_deinit(void);

/**
 * 开始扫描目标设备
 * @return 0成功，其他值失败
 */
int nimble_client_start_scan(void);

/**
 * 停止扫描
 * @return 0成功，其他值失败
 */
int nimble_client_stop_scan(void);

/**
 * 连接到指定设备
 * @param addr 目标设备地址
 * @return 0成功，其他值失败
 */
int nimble_client_connect_to_device(const ble_addr_t *addr);

/**
 * 断开client连接
 * @return 0成功，其他值失败
 */
int nimble_client_disconnect(void);

/**
 * 写数据到目标设备
 * @param data 要写入的数据
 * @param len 数据长度
 * @return 0成功，其他值失败
 */
int nimble_client_write_data(const uint8_t *data, uint16_t len);

/**
 * 检查client是否已连接
 * @return true已连接，false未连接
 */
bool nimble_client_is_connected(void);

/**
 * 获取client连接句柄
 * @return 连接句柄，0表示未连接
 */
uint16_t nimble_client_get_conn_handle(void);

/**
 * 检查是否正在扫描
 * @return true正在扫描，false未扫描
 */
bool nimble_client_is_scanning(void);

/**
 * 获取client连接状态
 * @return 连接状态结构体指针，NULL表示未连接
 */
const nimble_client_conn_state_t* nimble_client_get_state(void);

/**
 * 设置notify数据处理回调函数
 * @param callback 回调函数指针
 */
void nimble_client_set_notify_callback(nimble_client_notify_cb_t callback);

/**
 * 注册扫描结果处理函数（最多可注册 NIMBLE_CLIENT_MAX_SCAN_HANDLERS 个）
 * 注册后每个扫描到的广播会依次调用各处理函数，
 * 直到某个函数返回连接动作或全部返回忽略
 * @param cb 处理函数指针，NULL不允许注册
 * @return 0成功，-1参数错误，-2已注册满
 */
int nimble_client_register_scan_handler(nimble_client_scan_cb_t cb);

/**
 * 注销扫描结果处理函数
 * @param cb 已注册的处理函数指针
 * @return 0成功，-1参数错误，-3未找到该处理函数
 */
int nimble_client_unregister_scan_handler(nimble_client_scan_cb_t cb);

/**
 * @brief 扫描结果处理函数使用示例
 *
 *  // 1. 实现处理函数：扫描到指定广播后执行动作
 *  static nimble_client_scan_action_t my_scan_handler(const nimble_client_scan_result_t *result)
 *  {
 *      if (result->adv_len >= 2 && result->adv_data[0] == 0x02 && result->adv_data[1] == 0x01) {
 *          // 匹配到目标广播，可在此处理数据（如拷贝广播内容、上报事件）
 *          return NIMBLE_SCAN_IGNORE;          // 仅处理数据，不连接；返回 NIMBLE_SCAN_CONNECT 可发起连接
 *      }
 *      return NIMBLE_SCAN_IGNORE;
 *  }
 *
 *  // 2. 注册并开启持续扫描
 *  nimble_client_register_scan_handler(my_scan_handler);
 *  nimble_client_scan_keep_alive(true);        // 设备持续扫描，广播会不断分发给处理函数
 */

/**
 * 设置持续扫描模式
 * 开启后扫描常驻：发起连接、连接断开、扫描超时后都会自动恢复扫描，
 * 每个扫描到的广播都会分发给已注册的处理函数；
 * 处理函数返回连接动作时会暂停扫描去连接，连接结束后自动恢复扫描
 * @param keep true 开启持续扫描，false 关闭（仅在未连接时扫描，连接后不扫）
 */
void nimble_client_scan_keep_alive(bool keep);

/**
 * @brief 设置绑定成功回调函数
 * 
 * @param callback 
 */
void nimble_client_bind_success_callback(nimble_client_bind_success_cb_t callback);

/**
 * 获取设备MAC地址（从nimble_app模块）
 * @param mac_out 输出MAC地址的缓冲区（6字节）
 * @return 0成功，其他值失败
 */
extern const uint8_t* nimble_app_get_mac_address(void);

/**
 * 处理GAP事件（由主应用调用）
 * @param event GAP事件
 * @param arg 参数
 * @return 处理结果
 */
int nimble_client_handle_gap_event(struct ble_gap_event *event, void *arg);

/**
 * 默认的notify数据处理函数（可被用户重写）
 * @param conn_handle 连接句柄
 * @param char_handle 特征值句柄
 * @param data 接收到的数据
 * @param len 数据长度
 */
void nimble_client_default_notify_handler(uint16_t conn_handle, uint16_t char_handle,
                                        const uint8_t *data, uint16_t len);

/* ========== 配置常量 ========== */

/* 目标服务和特征值UUID */
#define NIMBLE_CLIENT_TARGET_SERVICE_UUID       0xFE70
#define NIMBLE_CLIENT_WRITE_CHAR_UUID           0x0001
#define NIMBLE_CLIENT_NOTIFY_CHAR_UUID          0x0002

/* 扫描参数 */
#define NIMBLE_CLIENT_SCAN_INTERVAL_MS          100
#define NIMBLE_CLIENT_SCAN_WINDOW_MS            100
#define NIMBLE_CLIENT_SCAN_TIMEOUT_MS           10000

/* 连接参数 */
#define NIMBLE_CLIENT_CONN_INTERVAL_MIN         24    /* 30ms */
#define NIMBLE_CLIENT_CONN_INTERVAL_MAX         40    /* 50ms */
#define NIMBLE_CLIENT_CONN_LATENCY              0
#define NIMBLE_CLIENT_CONN_TIMEOUT              200   /* 2000ms */

// #define BLE_NOTIFY_BIND_RESPONSE                2
// #define BLE_NOTIFY_BIND_RESPONSE_LEN            10
// #define BLE_NOTIFY_BIND_RESPONSE_SUCCESS        0

// #define BLE_AD_DATA_TYPE_BIND                   1
// #define BLE_AD_DATA_TYPE_RETURN_LINK            2

#ifdef __cplusplus
}
#endif

#endif /* NIMBLE_CLIENT_H */