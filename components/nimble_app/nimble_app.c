/* BLE */
#include "esp_nimble_hci.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* GATT client相关头文件 */
#include "hal_log.h"
#include "nimble_client.h"
#include "ble_gatt_tls.h"
#include "nimble_app.h"
#include "mbedtls/sha256.h"
#include "aciga_gatt_tls.h"

/* ========== 全局变量和数据结构定义 ========== */

/* GAP事件处理函数声明 */
static int nimble_server_gap_event(struct ble_gap_event *event, void *arg);
static uint8_t own_addr_type;

/* BLE存储配置初始化 */
void ble_store_config_init(void);

/* Server相关全局变量 */
static uint8_t _running = 0;
static uint8_t _svc_dat[22];
static uint8_t _dev_mac[6];

/* ========== Server功能实现 ========== */

/**
 * 设置服务数据
 * @param svc_dat 服务数据缓冲区
 * @param pid 产品ID
 * @param did 设备ID
 * @param mac MAC地址
 * @return 服务数据长度
 */
static int svc_dat_set(uint8_t *svc_dat, uint32_t pid, const char *did, const uint8_t *mac)
{
    int svc_len = 0;

    // uuid
    // svc_dat[svc_len ++] = 0x70;
    // svc_dat[svc_len ++] = 0xFE;
    svc_dat[svc_len ++] = 0xAC;
    svc_dat[svc_len ++] = 0xAC;

    // flag
    svc_dat[svc_len ++] = 0x04;
    svc_dat[svc_len ++] = 0x00;

    // pid
    svc_dat[svc_len ++] = (pid >> 24) & 0xFF;
    svc_dat[svc_len ++] = (pid >> 16) & 0xFF;
    svc_dat[svc_len ++] = (pid >> 8) & 0xFF;
    svc_dat[svc_len ++] = pid & 0xFF;

    // did
    if (did) {
        memcpy(svc_dat + svc_len, did, 8);
    } else {
        memset(svc_dat + svc_len, 0, 8);
    }
    svc_len += 8;

    // mac
    memcpy(svc_dat + svc_len, mac, 6);
    svc_len += 6;

    return svc_len;
}

/**
 * 启动BLE广播
 * 配置为通用可发现模式和无定向可连接模式
 */
static void start_advertise(void)
{
    struct ble_gap_adv_params adv_params;
    struct ble_hs_adv_fields fields;
    const char *name;
    int rc;

    memset(&fields, 0, sizeof fields);

    fields.flags = BLE_HS_ADV_F_DISC_GEN |
                   BLE_HS_ADV_F_BREDR_UNSUP;

    fields.svc_data_uuid16 = _svc_dat;
    fields.svc_data_uuid16_len = sizeof(_svc_dat);

    rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        hal_log_err("设置广播数据失败; rc=%d\n", rc);
        return;
    }

    memset(&fields, 0, sizeof fields);
    name = ble_svc_gap_device_name();
    fields.name = (uint8_t *)name;
    fields.name_len = strlen(name);
    fields.name_is_complete = 1;

    rc = ble_gap_adv_rsp_set_fields(&fields);
    if (rc != 0) {
        hal_log_err("设置扫描响应数据失败; rc=%d\n", rc);
        return;
    }

    /* 开始广播 */
    // memset(&adv_params, 0, sizeof adv_params);
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    adv_params.itvl_min = 160;
    adv_params.itvl_max = 160;
    rc = ble_gap_adv_start(own_addr_type, NULL, BLE_HS_FOREVER,
                           &adv_params, nimble_server_gap_event, NULL);
    if (rc != 0) {
        hal_log_err("启动广播失败; rc=%d\n", rc);
        return;
    }

    hal_log_info("BLE广播已启动");
}

/* ========== GAP事件处理 ========== */

/**
 * NimBLE主机GAP事件回调函数
 * 处理服务器端的连接、断开、广播等事件
 */
static int nimble_server_gap_event(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        /* 新连接建立或连接尝试失败 */
        hal_log_info("连接事件: %s; status=%d",
                    event->connect.status == 0 ? "成功" : "失败",
                    event->connect.status);

        if (event->connect.status == 0) {
            /* 作为服务器接受连接 */
            hal_log_info("作为服务器接受连接");
        } else {
            /* 连接失败，重新开始广播 */
            start_advertise();
        }
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        hal_log_info("断开连接; reason=%d", event->disconnect.reason);
        /* 重置GATT TLS连接句柄 */
        ble_gatt_tls_reset_connection();
        
        /* 服务器连接断开，重新开始广播 */
        hal_log_info("服务器连接断开");
        start_advertise();
        return 0;

    case BLE_GAP_EVENT_CONN_UPDATE:
        /* 连接参数更新 */
        hal_log_info("连接参数更新; status=%d", event->conn_update.status);
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        hal_log_info("广播完成; reason=%d", event->adv_complete.reason);
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
        hal_log_info("订阅事件; conn_handle=%d attr_handle=%d "
                    "reason=%d prevn=%d curn=%d previ=%d curi=%d\n",
                    event->subscribe.conn_handle,
                    event->subscribe.attr_handle,
                    event->subscribe.reason,
                    event->subscribe.prev_notify,
                    event->subscribe.cur_notify,
                    event->subscribe.prev_indicate,
                    event->subscribe.cur_indicate);
        return 0;

    case BLE_GAP_EVENT_MTU:
        hal_log_info("MTU更新事件; conn_handle=%d cid=%d mtu=%d\n",
                    event->mtu.conn_handle,
                    event->mtu.channel_id,
                    event->mtu.value);
        return 0;
    }

    return 0;
}

/* ========== 初始化和控制函数 ========== */

/**
 * NimBLE同步回调函数
 * 当NimBLE主机同步完成后调用
 */
static void nimble_on_sync(void)
{
    int rc;

    rc = ble_hs_util_ensure_addr(0);
    assert(rc == 0);

    /* 确定广播时使用的地址类型（暂不使用隐私保护） */
    rc = ble_hs_id_infer_auto(0, &own_addr_type);
    if (rc != 0) {
        hal_log_err("确定地址类型失败; rc=%d\n", rc);
        return;
    }

    ble_att_set_preferred_mtu(GATT_REMOTE_MTU_MAX);

    hal_log_info("NimBLE同步完成，开始广播和扫描");

    /* 同时启动server广播和client扫描 */
    // start_advertise();

    /* 延迟启动扫描，避免冲突 */
    vTaskDelay(500 / portTICK_PERIOD_MS);
    nimble_client_start_scan();
}

/**
 * NimBLE主机任务
 * @param param 任务参数（未使用）
 */
static void nimble_host_task(void *param)
{
    hal_log_info("NimBLE主机任务启动");
    /* 此函数只有在调用nimble_port_stop()时才会返回 */
    nimble_port_run();

    hal_log_info("NimBLE主机任务停止");
    nimble_port_freertos_deinit();
}

/* ========== 外部接口函数 ========== */

/* GATT TLS服务初始化声明 */
/**
 * 启动NimBLE应用
 * 同时支持BLE server和client功能
 *
 * @param name 设备名称
 * @param psk 预共享密钥
 * @param did 设备ID
 * @param mac MAC地址
 * @param pid 产品ID
 */
void nimble_app_start(const char *name, const char *did, const uint8_t *mac, uint32_t pid)
{
    if (_running) {
        hal_log_info("NimBLE应用已在运行");
        return;
    }
    _running = 1;

    /* 初始化NimBLE端口 */
    nimble_port_init();

    /* 初始化NimBLE主机配置 */
    ble_hs_cfg.sync_cb = nimble_on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    /* 初始化GAP和GATT服务 */
    ble_svc_gap_init();
    ble_svc_gatt_init();

    /* 初始化GATT TLS服务 */
    int rc = gatt_tls_srv_init();
    assert(rc == 0);

    /* 初始化client模块 */
    nimble_client_init();

    /* 设置服务数据和设备信息 */
    svc_dat_set(_svc_dat, pid, did, mac);
    memcpy(_dev_mac, mac, 6);

    /* 设置默认设备名称 */
    rc = ble_svc_gap_device_name_set(name);
    assert(rc == 0);

    /* 初始化存储配置 */
    ble_store_config_init();

    /* 启动NimBLE主机任务 */
    nimble_port_freertos_init(nimble_host_task);

    hal_log_info("NimBLE应用启动完成");
}

/**
 * 停止NimBLE应用
 */
void nimble_app_stop(void)
{
    if (!_running) {
        hal_log_info("NimBLE应用未在运行");
        return;
    }
    _running = 0;

    hal_log_info("停止NimBLE应用");

    /* 停止client模块 */
    nimble_client_deinit();

    /* 停止NimBLE端口 */
    nimble_port_stop();
    nimble_port_deinit();

    hal_log_info("NimBLE应用已停止");
}

/**
 * 获取设备MAC地址
 * @return MAC地址指针（6字节），如果未初始化则返回NULL
 */
const uint8_t* nimble_app_get_mac_address(void)
{
    return _dev_mac;
}

void nimble_adv_start(void)
{
    start_advertise();
}

void nimble_adv_stop(void)
{
    ble_gap_adv_stop();
}