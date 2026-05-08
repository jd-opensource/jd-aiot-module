/**
 * @file nimble_client.c
 * @brief ESP32-C3 NimBLE客户端实现
 * 
 * 本文件实现了基于NimBLE协议栈的BLE客户端功能，包括：
 * - BLE客户端初始化和反初始化
 * - 设备扫描和连接管理
 * - GATT服务和特征值发现
 * - 数据读写操作
 * - 通知处理
 * - GAP事件处理
 */
#include "nimble_client.h"
#include "hal_log.h"
#include "dev_info.h"
#include "esp_nimble_hci.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "host/ble_gatt.h"
#include "host/ble_uuid.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <stdlib.h>

/* ========== 常量定义 ========== */
#define INIT_PACKET_MAX_RETRIES         5               // 初始化数据包最大重试次数
#define INIT_PACKET_RETRY_DELAY_MS      500             // 初始化数据包重试延迟
#define TARGET_DEVICE_RSSI_THRESHOLD    -75             // 目标设备RSSI阈值
#define SCAN_RESTART_DELAY_MS           100             // 扫描重启延迟

/* ========== 内部数据结构和变量 ========== */

/* 目标服务和特征值UUID定义 */
static const ble_uuid16_t target_service_uuid = BLE_UUID16_INIT(NIMBLE_CLIENT_TARGET_SERVICE_UUID);
static const ble_uuid16_t write_char_uuid = BLE_UUID16_INIT(NIMBLE_CLIENT_WRITE_CHAR_UUID);
static const ble_uuid16_t notify_char_uuid = BLE_UUID16_INIT(NIMBLE_CLIENT_NOTIFY_CHAR_UUID);

/* Client连接状态管理 */
static nimble_client_conn_state_t client_state = {0};
static bool client_scanning = false;
static bool client_connected = false;

/* Notify数据处理回调函数 */
static nimble_client_notify_cb_t notify_callback = NULL;
static nimble_client_bind_success_cb_t bind_success_callback = NULL;

/* 初始化数据包发送相关 */
static uint8_t init_packet_retry_count = 0;
static bool init_packet_sent = false;

static bool is_bind_request = false;
static uint8_t server_mac[6] = {0};

/* ========== 内部函数声明 ========== */

/* 工具函数 */
static bool check_target_service(const uint8_t *adv_data, uint8_t adv_len);
static int check_target_ad_type(const uint8_t *adv_data, uint8_t adv_len);
static int check_server_mac(const uint8_t *adv_data, uint8_t adv_len);
static int send_init_packet(void);
static void retry_init_packet_task(void *param);
static void bind_response_handle(const uint8_t *data, uint16_t len);

/* GATT回调函数 */
static int gatt_disc_svc_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                            const struct ble_gatt_svc *service, void *arg);
static int gatt_disc_chr_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                            const struct ble_gatt_chr *chr, void *arg);
static int custom_subscribe_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                            struct ble_gatt_attr *attr, void *arg);
static int exchange_mtu_cb(uint16_t conn_handle, const struct ble_gatt_error *error, 
                            uint16_t mtu, void *arg);

/**
 * @brief 检查广播数据中是否包含目标服务UUID
 * @param adv_data 广播数据
 * @param adv_len 广播数据长度
 * @return true 包含目标服务UUID，false 不包含
 */
static bool check_target_service(const uint8_t *adv_data, uint8_t adv_len)
{
    if (adv_data == NULL || adv_len < 3) {
        return false;
    }

    uint8_t i = 0;
    uint8_t field_len = adv_data[i];
    
    if (field_len == 0 || i + field_len >= adv_len) {
        return false;
    }

    uint8_t field_type = adv_data[i + 1];

    if (field_len > 10) {
        return false;
    }

    /* 检查完整的16位服务UUID列表 */
    if (field_type == 0x16 && field_len >= 3) {
        uint16_t uuid = (adv_data[3] << 8) | adv_data[2];
        if (uuid == NIMBLE_CLIENT_TARGET_SERVICE_UUID) {
            hal_log_info("发现目标服务UUID: 0x%04X", uuid);
            return true;
        }
    }
    return false;
}

static int check_target_ad_type(const uint8_t *adv_data, uint8_t adv_len)
{
    if (adv_data == NULL || adv_len < 3) {
        hal_log_err("adv_data is null or adv_len is less than 3");
        return -1;
    }

    uint8_t i = 0;
    uint8_t field_len = adv_data[i];
    
    if (field_len == 0 || i + field_len >= adv_len) {
        hal_log_err("data error");
        return -1;
    }

    uint8_t ad_data_type = adv_data[4];
    // hal_log_err("check_target_ad_type 0x%02X", ad_data_type);
    return ad_data_type;
}

static int check_server_mac(const uint8_t *adv_data, uint8_t adv_len)
{
    if (adv_data == NULL || adv_len < 3) {
        hal_log_err("adv_data is null or adv_len is less than 3");
        return 0;
    }
#if 0
    if (adv_data[5] == server_mac[0] &&
        adv_data[6] == server_mac[1] &&
        adv_data[7] == server_mac[2] &&
        adv_data[8] == server_mac[3] &&
        adv_data[9] == server_mac[4] &&
        adv_data[10] == server_mac[5]) {
            hal_log_info("Connect to bind device:%02x:%02x:%02x:%02x:%02x:%02x",
                        server_mac[0], server_mac[1], server_mac[2], 
                        server_mac[3], server_mac[4], server_mac[5]);
            return 1;
    }
#endif
    const uint8_t *mac_addr = nimble_app_get_mac_address();
    if (!mac_addr) {
        hal_log_err("nimble_app_get_mac_address Failed");
        return 0;
    }
    if (adv_data[5] == mac_addr[0] &&
        adv_data[6] == mac_addr[1] &&
        adv_data[7] == mac_addr[2] &&
        adv_data[8] == mac_addr[3] &&
        adv_data[9] == mac_addr[4] &&
        adv_data[10] == mac_addr[5]) {
            hal_log_info("Connect to bind device:%02x:%02x:%02x:%02x:%02x:%02x",
                        mac_addr[0], mac_addr[1], mac_addr[2], 
                        mac_addr[3], mac_addr[4], mac_addr[5]);
            return 1;
    }

    return 0;
}

/**
 * @brief 发送初始化数据包
 * @return 0 成功，其他值失败
 */
static int send_init_packet(void)
{
    if (!client_connected || client_state.write_char_handle == 0) {
        hal_log_err("无法发送初始化数据包: 客户端未连接或写特征值未发现");
        return -1;
    }

    /* 获取MAC地址 */
    const uint8_t *mac_addr = nimble_app_get_mac_address();
    if (!mac_addr) {
        hal_log_err("nimble_app_get_mac_address Failed");
        return -2;
    }

    /* 构建初始化数据包：0x07 + 0x01 + MAC地址(6字节) = 8字节 */
    uint8_t init_packet[9];
    init_packet[0] = 0x00;
    init_packet[1] = 0x07;
    init_packet[2] = 0x01;
    memcpy(&init_packet[3], mac_addr, 6);

    hal_log_info("Send init data:0x%02X 0x%02X 0x%02X 0x%02X 0x%02X 0x%02X 0x%02X 0x%02X 0x%02X (重试次数: %d/%d)",
                init_packet[0], init_packet[1],
                init_packet[2], init_packet[3], init_packet[4],
                init_packet[5], init_packet[6], init_packet[7],init_packet[8],
                init_packet_retry_count, INIT_PACKET_MAX_RETRIES);

    int rc = ble_gattc_write_no_rsp_flat(client_state.conn_handle, client_state.write_char_handle, init_packet, sizeof(init_packet));
    if (rc != 0) {
        hal_log_err("ble_gattc_write_no_rsp_flat Failed: %d", rc);
        return rc;
    }

    return 0;
}

/**
 * @brief 重试发送初始化数据包的任务
 * @param param 任务参数（未使用）
 */
static void retry_init_packet_task(void *param)
{
    vTaskDelay(INIT_PACKET_RETRY_DELAY_MS / portTICK_PERIOD_MS);

    if (client_connected && !init_packet_sent && init_packet_retry_count < INIT_PACKET_MAX_RETRIES) {
        init_packet_retry_count++;
        hal_log_info("重试发送初始化数据包(第%d次重试)", init_packet_retry_count);

        int rc = send_init_packet();
        if (rc != 0 && init_packet_retry_count < INIT_PACKET_MAX_RETRIES) {
            /* 继续重试 */
            xTaskCreate(retry_init_packet_task, "retry_init", 1024, NULL, 5, NULL);
        } else if (rc != 0) {
            hal_log_err("send_init_packet Failed, MAX retry time");
        } else if (rc == 0) {
            init_packet_retry_count = 0;
            hal_log_info("send_init_packet Success");
        }
    }

    vTaskDelete(NULL);
}

static void bind_response_handle(const uint8_t *data, uint16_t len)
{
    if (len != 10) {
        hal_log_err("len is not 10");
        return;
    }
    uint16_t ad_data_len = data[1] << 8 | data[0];
    uint8_t type = data[2];
    uint8_t result = data[3];
    if (result != BLE_NOTIFY_BIND_RESPONSE_SUCCESS) {
        hal_log_err("bind response result: %d", result);
        return;
    }
    hal_log_debug("ad_data_len:%d, type:%d", ad_data_len, type);
    printf("ble bind mac:");
    for (int i = 0; i < 6; i++) {
        server_mac[i] = data[4 + i];
        printf("%d, ", server_mac[i]);
    }
    printf("\n");

    bind_success_callback(server_mac);

    return;
}

/* ========== GATT回调函数实现 ========== */

/**
 * @brief GATT服务发现回调函数
 * @param conn_handle 连接句柄
 * @param error 错误信息
 * @param service 发现的服务
 * @param arg 用户参数
 * @return 0 继续处理，其他值停止处理
 */
static int gatt_disc_svc_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                           const struct ble_gatt_svc *service, void *arg)
{
    if (error->status != 0 && error->status != BLE_HS_EDONE) {
        hal_log_err("Service discovery failed: %d", error->status);
        return 0;
    }

    if (error->status == BLE_HS_EDONE) {
        hal_log_info("Service discovery complete.");
    }

    if (service == NULL) {
        if (client_state.service_discovered) {
            hal_log_info("Start discovery char characteristic");
            int rc = ble_gattc_disc_all_chrs(conn_handle,
                                           client_state.service_start_handle,
                                           client_state.service_end_handle,
                                           gatt_disc_chr_cb, NULL);
            if (rc != 0) {
                hal_log_err("ble_gattc_disc_all_chrs Failed: %d", rc);
            }
        }
        return 0;
    }

    /* 检查是否为目标服务 */
    if (ble_uuid_cmp(&service->uuid.u, &target_service_uuid.u) == 0) {
        hal_log_info("Discovey Target Service UUID=0x%04X, start_handle=%d, end_handle=%d",
                    NIMBLE_CLIENT_TARGET_SERVICE_UUID, service->start_handle, service->end_handle);

        client_state.service_start_handle = service->start_handle;
        client_state.service_end_handle = service->end_handle;
        client_state.service_discovered = true;
    }

    return 0;
}

/**
 * @brief GATT特征值发现回调函数
 * @param conn_handle 连接句柄
 * @param error 错误信息
 * @param chr 发现的特征值
 * @param arg 用户参数
 * @return 0 继续处理，其他值停止处理
 */
static int gatt_disc_chr_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                           const struct ble_gatt_chr *chr, void *arg)
{
    if (error->status != 0 && error->status != BLE_HS_EDONE) {
        hal_log_err("特征值发现错误: %d", error->status);
        return 0;
    }

    if (error->status == BLE_HS_EDONE) {
        hal_log_info("特征值发现完成");
    }

    if (chr == NULL) {
        /* 特征值发现完成 */
        client_state.chars_discovered = true;

        /* 如果发现了通知特征值，启用通知 */
        if (client_state.notify_char_handle != 0) {
            hal_log_info("enable notify_char_handle");
            uint8_t notify_enable[2] = {0x01, 0x00}; /* 启用通知 */
            int rc = ble_gattc_write_flat(conn_handle,
                                        client_state.notify_desc_handle,
                                        notify_enable, sizeof(notify_enable),
                                        custom_subscribe_cb, NULL);
            if (rc != 0) {
                hal_log_err("enable notify_char_handle Failed: %d", rc);
            }
        }

        hal_log_info("Feature value discovery completed - write_handle=%d, notify_handle=%d",
                    client_state.write_char_handle, client_state.notify_char_handle);
        return 0;
    }

    /* 检查特征值UUID */
    if (ble_uuid_cmp(&chr->uuid.u, &write_char_uuid.u) == 0) {
        hal_log_info("Discover the characteristics of the eigenvalues UUID=0x%04X, handle=%d", 
                    NIMBLE_CLIENT_WRITE_CHAR_UUID, chr->val_handle);
        client_state.write_char_handle = chr->val_handle;
    } else if (ble_uuid_cmp(&chr->uuid.u, &notify_char_uuid.u) == 0) {
        hal_log_info("Discovery notify  UUID=0x%04X, handle=%d", 
                    NIMBLE_CLIENT_NOTIFY_CHAR_UUID, chr->val_handle);
        client_state.notify_char_handle = chr->val_handle;
        client_state.notify_desc_handle = chr->val_handle + 1; /* 通常描述符在特征值句柄+1 */
    }

    return 0;
}

/**
 * @brief GATT写操作回调函数
 * @param conn_handle 连接句柄
 * @param error 错误信息
 * @param attr 属性
 * @param arg 用户参数
 * @return 0 成功
 */
static int custom_subscribe_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                        struct ble_gatt_attr *attr, void *arg)
{
    if (error->status == 0) {
        hal_log_info("写操作成功");
        if (attr && attr->handle == client_state.notify_desc_handle) {
            client_state.notify_enabled = true;
            hal_log_debug("notify_enabled");
        }
    } else {
        hal_log_err("写操作失败: %d", error->status);
    }

#if 0
    if (is_bind_request) {
        is_bind_request = false;
        if (!init_packet_sent) {
            init_packet_retry_count = 0;
            int rc = send_init_packet();
            if (rc == 0) {
                init_packet_sent = true;
                // set kv_bind_status
            } else {
                hal_log_err("retry_init_packet_task start");
                xTaskCreate(retry_init_packet_task, "bind_retry_init", 1024, NULL, 5, NULL);
            }
        }
    }
#endif

    int rc = ble_gattc_exchange_mtu(conn_handle, exchange_mtu_cb, NULL);
    if (rc != 0) {
        hal_log_err("ble_gattc_exchange_mtu Failed: %d", rc);
    }

    return 0;
}

/**
 * @brief MTU交换回调函数
 * @param conn_handle 连接句柄
 * @param error 错误信息
 * @param mtu 新的MTU值
 * @param arg 用户参数
 * @return 0 成功
 */
static int exchange_mtu_cb(uint16_t conn_handle, const struct ble_gatt_error *error, 
                          uint16_t mtu, void *arg)
{
    if (error->status == 0) {
        hal_log_info("MTU交换成功, 新MTU: %d", mtu);
        if (is_bind_request) {
            is_bind_request = false;
            if (!init_packet_sent) {
                init_packet_retry_count = 0;
                int rc = send_init_packet();
                if (rc == 0) {
                    init_packet_sent = true;
                    // set kv_bind_status
                } else {
                    hal_log_err("retry_init_packet_task start");
                    xTaskCreate(retry_init_packet_task, "bind_retry_init", 1024, NULL, 5, NULL);
                }
            }
        }
    } else {
        hal_log_err("MTU交换失败: %d", error->status);
    }
    return 0;
}

/* ========== 公共接口函数实现 ========== */

/**
 * @brief 初始化NimBLE Client
 * @return 0 成功，其他值失败
 */
int nimble_client_init(void)
{
    ble_bind_info_t bind_info;
    int ret = get_ble_bind_info(&bind_info);
    if (ret < 0) {
        hal_log_err("get_ble_bind_info failed; ret:%d", ret);
    }
    if (bind_info.status != BLE_BIND_STATUS_FALSE) {
        memcpy(server_mac, bind_info.mac, 6);
    }

    /* 重置所有状态 */
    memset(&client_state, 0, sizeof(client_state));
    client_scanning = false;
    client_connected = false;

    /* 重置初始化数据包状态 */
    init_packet_retry_count = 0;
    init_packet_sent = false;

    hal_log_info("NimBLE Client init completed");
    return 0;
}

/**
 * @brief 反初始化NimBLE Client
 */
void nimble_client_deinit(void)
{
    /* 停止扫描和断开连接 */
    if (client_scanning) {
        nimble_client_stop_scan();
    }

    if (client_connected) {
        nimble_client_disconnect();
    }

    /* 重置所有状态 */
    memset(&client_state, 0, sizeof(client_state));
    client_scanning = false;
    client_connected = false;
    notify_callback = NULL;

    hal_log_info("NimBLE Client deinit completed");
}

/**
 * @brief 开始扫描目标设备
 * @return 0 成功，其他值失败
 */
int nimble_client_start_scan(void)
{
    if (client_scanning) {
        hal_log_info("Scanning in progress");
        return 0;
    }

    /* 配置扫描参数 */
    struct ble_gap_disc_params disc_params = {0};
    disc_params.filter_duplicates = 1;
    disc_params.passive = 1;
    disc_params.itvl = NIMBLE_CLIENT_SCAN_INTERVAL_MS;
    disc_params.window = NIMBLE_CLIENT_SCAN_WINDOW_MS;
    disc_params.filter_policy = 0;
    disc_params.limited = 0;

    int rc = ble_gap_disc(BLE_OWN_ADDR_PUBLIC, BLE_HS_FOREVER, &disc_params, 
                         nimble_client_handle_gap_event, NULL);
    if (rc != 0) {
        hal_log_err("Start scan Failed: %d", rc);
        return rc;
    }

    client_scanning = true;
    hal_log_info("Start scanning the target device(Service UUID: 0x%04X)", NIMBLE_CLIENT_TARGET_SERVICE_UUID);
    return 0;
}

/**
 * @brief 停止扫描
 * @return 0 成功，其他值失败
 */
int nimble_client_stop_scan(void)
{
    if (!client_scanning) {
        hal_log_info("The scan is not in progress.");
        return 0;
    }

    int rc = ble_gap_disc_cancel();
    if (rc != 0) {
        hal_log_err("Stop scan Failed: %d", rc);
        return rc;
    }

    client_scanning = false;
    hal_log_info("Scanning has been stopped.");
    return 0;
}

/**
 * @brief 连接到指定设备
 * @param addr 目标设备地址
 * @return 0 成功，其他值失败
 */
int nimble_client_connect_to_device(const ble_addr_t *addr)
{
    if (addr == NULL) {
        hal_log_err("Device addr is NULL");
        return -1;
    }

    if (addr->val[0] == server_mac[0] &&
        addr->val[1] == server_mac[1] &&
        addr->val[2] == server_mac[2] &&
        addr->val[3] == server_mac[3] &&
        addr->val[4] == server_mac[4] &&
        addr->val[5] == server_mac[5]) {
        hal_log_info("Connect to bind device:%02x:%02x:%02x:%02x:%02x:%02x",
                        server_mac[0], server_mac[1], server_mac[2], 
                        server_mac[3], server_mac[4], server_mac[5]);
    } else {
        hal_log_info("%02x:%02x:%02x:%02x:%02x:%02x",
                        addr->val[0], addr->val[1], addr->val[2], 
                        addr->val[3], addr->val[4], addr->val[5]);
        if (!is_bind_request) {
            return 0;
        }
    }

    /* 停止扫描 */
    nimble_client_stop_scan();

    /* 配置连接参数 */
    struct ble_gap_conn_params conn_params = {0};
    conn_params.scan_itvl = 0x0010;
    conn_params.scan_window = 0x0010;
    conn_params.itvl_min = NIMBLE_CLIENT_CONN_INTERVAL_MIN;
    conn_params.itvl_max = NIMBLE_CLIENT_CONN_INTERVAL_MAX;
    conn_params.latency = NIMBLE_CLIENT_CONN_LATENCY;
    conn_params.supervision_timeout = NIMBLE_CLIENT_CONN_TIMEOUT;
    conn_params.min_ce_len = 0;
    conn_params.max_ce_len = 0;

    int rc = ble_gap_connect(BLE_OWN_ADDR_PUBLIC, addr, 3000, &conn_params, 
                            nimble_client_handle_gap_event, NULL);
    if (rc != 0) {
        hal_log_err("Connect Failed: %d", rc);
        /* 重新开始扫描 */
        nimble_client_start_scan();
        return rc;
    }

    hal_log_info("Connecting to the device...");
    return 0;
}

/**
 * @brief 断开客户端连接
 * @return 0 成功，其他值失败
 */
int nimble_client_disconnect(void)
{
    if (!client_connected) {
        hal_log_info("client is not connected");
        return 0;
    }

    int rc = ble_gap_terminate(client_state.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    if ((rc != 0) && (rc != BLE_HS_ENOTCONN)) {
        hal_log_err("Failed to disconnect: %d", rc);
        return rc;
    }

    /* 重置初始化数据包状态 */
    init_packet_retry_count = 0;
    init_packet_sent = false;

    hal_log_info("The client connection is being disconnected...");
    return 0;
}

/**
 * @brief 写数据到目标设备
 * @param data 要写入的数据
 * @param len 数据长度
 * @return 0 成功，其他值失败
 */
int nimble_client_write_data(const uint8_t *data, uint16_t len)
{
    if (data == NULL || len == 0) {
        hal_log_err("data is NULL or len == 0");
        return -1;
    }

    if (!client_connected || client_state.write_char_handle == 0) {
        hal_log_err("client is not connected or write_char_handle is 0");
        return -2;
    }

    int rc = ble_gattc_write_flat(client_state.conn_handle,
                                client_state.write_char_handle,
                                data, len, NULL, NULL);
    if (rc != 0) {
        hal_log_err("write data failed: %d", rc);
        return rc;
    }

    hal_log_info("write data success, len=%d", len);
    return 0;
}

/**
 * @brief 检查客户端是否已连接
 * @return true 已连接，false 未连接
 */
bool nimble_client_is_connected(void)
{
    return client_connected;
}

/**
 * @brief 获取客户端连接句柄
 * @return 连接句柄，0表示未连接
 */
uint16_t nimble_client_get_conn_handle(void)
{
    return client_connected ? client_state.conn_handle : 0;
}

/**
 * @brief 检查是否正在扫描
 * @return true 正在扫描，false 未扫描
 */
bool nimble_client_is_scanning(void)
{
    return client_scanning;
}

/**
 * @brief 获取客户端连接状态
 * @return 连接状态结构体指针，NULL表示未连接
 */
const nimble_client_conn_state_t* nimble_client_get_state(void)
{
    return client_connected ? &client_state : NULL;
}

/**
 * @brief 设置notify数据处理回调函数
 * @param callback 回调函数指针
 */
void nimble_client_set_notify_callback(nimble_client_notify_cb_t callback)
{
    notify_callback = callback;
    hal_log_debug("set notify callback: %p", callback);
}

void nimble_client_bind_success_callback(nimble_client_bind_success_cb_t callback)
{
    bind_success_callback = callback;
    hal_log_debug("set ble bind success callback: %p", callback);
}

/* ========== GAP事件处理函数 ========== */

/**
 * @brief 处理GAP事件（由主应用调用）
 * @param event GAP事件
 * @param arg 参数
 * @return 处理结果
 */
int nimble_client_handle_gap_event(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    // case BLE_GAP_EVENT_CONNECT:
    case BLE_GAP_EVENT_LINK_ESTAB:
        if (event->connect.status == 0) {
            /* 连接成功，检查是否为Clinet连接 */
            if (client_scanning || !client_connected) {
                int rc;
                client_connected = true;
                client_state.conn_handle = event->connect.conn_handle;

                /* 重置发现状态 */
                client_state.service_discovered = false;
                client_state.chars_discovered = false;
                client_state.notify_enabled = false;

                /* 开始服务发现 */
                hal_log_info("Start service discovery");
                rc = ble_gattc_disc_all_svcs(event->connect.conn_handle, gatt_disc_svc_cb, NULL);
                if (rc != 0) {
                    hal_log_err("Service discovery Failed: %d", rc);
                }
            }
        } else {
            /* 连接失败 */
            hal_log_err("Client connection Failed: %d", event->connect.status);
            if (!client_scanning) {
                /* 如果是Client连接失败，重新开始扫描 */
                nimble_client_start_scan();
            }
        }
        return 0;
    case BLE_GAP_EVENT_MTU:
        return 0;
    case BLE_GAP_EVENT_SUBSCRIBE:
        hal_log_info("Subscribe event: conn_handle=%d, attr_handle=%d, reason=%d",
                        event->subscribe.conn_handle,
                        event->subscribe.attr_handle,
                        event->subscribe.reason);
        if (event->subscribe.cur_notify) {
            hal_log_info("Notifyications enable\n");
        } else {
            hal_log_info("Notifyications disable\n");
        }
        
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        /* 判断是否为客户端连接断开 */
        if (client_connected && client_state.conn_handle == event->disconnect.conn.conn_handle) {
            hal_log_info("Client disconnected, reason: %d", event->disconnect.reason);
            client_connected = false;
            memset(&client_state, 0, sizeof(client_state));

            /* 重置初始化数据包状态 */
            init_packet_retry_count = 0;
            init_packet_sent = false;
            hal_log_info("Reset the init data packet status");

            /* 重新开始扫描 */
            nimble_client_start_scan();
        }
        return 0;

    case BLE_GAP_EVENT_DISC:
        if (client_scanning) {
            /* 检查广播数据中是否包含目标服务UUID */
            if (check_target_service(event->disc.data, event->disc.length_data)) {
                hal_log_info("Locate the target device, RSSI: %d", event->disc.rssi);
                int ret = check_target_ad_type(event->disc.data, event->disc.length_data);
                if (ret == BLE_AD_DATA_TYPE_BIND) {
                    if (event->disc.rssi < TARGET_DEVICE_RSSI_THRESHOLD) {
                        return 0;
                    }
                    hal_log_info("BLE_AD_DATA_TYPE_BIND");
                    is_bind_request = true;
                } else if (ret == BLE_AD_DATA_TYPE_RETURN_LINK) {
                    //hal_log_err("BLE_AD_DATA_TYPE_RETURN_LINK");
                    is_bind_request = false;
                    if (!check_server_mac(event->disc.data, event->disc.length_data)) {
                        return 0;
                    }
                } else {
                    return 0;
                }
                /* 连接到目标设备 */
                nimble_client_connect_to_device(&event->disc.addr);
                // }
            }
        }
        return 0;

    case BLE_GAP_EVENT_DISC_COMPLETE:
        hal_log_info("Scan completion event, reason: %d", event->disc_complete.reason);
        client_scanning = false;
        /* 如果没有连接，重新开始扫描 */
        if (!client_connected) {
            hal_log_info("Start scanning again after the scan is completed.delay %dms", SCAN_RESTART_DELAY_MS);
            vTaskDelay(SCAN_RESTART_DELAY_MS / portTICK_PERIOD_MS);
            nimble_client_start_scan();
        }
        return 0;

    case BLE_GAP_EVENT_NOTIFY_RX:
        /* 处理通知数据 */
        if (client_connected && event->notify_rx.conn_handle == client_state.conn_handle) {
            struct os_mbuf *om = event->notify_rx.om;
            uint8_t data[256] = {0};
            uint16_t data_len = OS_MBUF_PKTLEN(event->notify_rx.om);
            int rc = ble_hs_mbuf_to_flat(om, data, data_len, NULL);
            if (rc != 0) {
                hal_log_err("Failed to parse the notification data");
            } else {
                if (data[2] == BLE_NOTIFY_BIND_RESPONSE) {
                    hal_log_debug("recv bind response");
                    bind_response_handle(data, data_len);
                } else {
                    if (notify_callback) {
                        notify_callback(event->notify_rx.conn_handle, 
                                    event->notify_rx.attr_handle, data, data_len);
                    } else {
                        nimble_client_default_notify_handler(event->notify_rx.conn_handle, 
                                    event->notify_rx.attr_handle, data, data_len);
                    }
                }
            }
        }
        return 0;

    default:
        return 0;
    }
}

/**
 * @brief 默认的notify数据处理函数
 * @param conn_handle 连接句柄
 * @param char_handle 特征值句柄
 * @param data 接收到的数据
 * @param len 数据长度
 */
void nimble_client_default_notify_handler(uint16_t conn_handle, uint16_t char_handle,
                                        const uint8_t *data, uint16_t len)
{
    hal_log_debug("nimble_client_default_notify_handler: conn_handle=%d, char_handle=%d, len=%d",
                conn_handle, char_handle, len);
    
    /* 这里可以添加默认的数据处理逻辑 */
    if (data && len > 0) {
        hal_log_debug("receive data: 0x%02X...", data[0]);
    }
}