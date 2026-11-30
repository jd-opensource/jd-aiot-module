/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include "esp_nimble_hci.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "joyinside_log.h"
#include "joyinside_timer.h"
#include "prox_wakeup_mic.h"
#include "prox_wakeup_ble.h"
#include "prox_wakeup_ble_dev.h"

#define ADV_TYPE_SVC_UUID (0x16)
#define SVC_UUID (0xA870)

#define NGE_MSG_ID (0x10)

#define MIN_MSG_LEN (5)
#define NEG_MSG_DATA_LEN (6)

#define ADV_LEN_IDX (0)
#define ADV_TYPE_IDX (1)
#define ADV_UUID_LSB_IDX (2)
#define ADV_UUID_MSB_IDX (3)
#define ADV_MSG_ID_IDX (4)
#define ADV_MSG_DATA_IDX (5)
#define MSG_EXTRA_COST (5)

#define DEV_TYPE_S3_SCORE (20)
#define DEV_TYPE_P2_SCORE (30)
#define DEV_TYPE_P5_SCORE (40)

#define NET_AVAI_SCORE (40)

#define ADV_DURATION_MS(duration) (duration - 20)
#define ADV_ITVL_MS (20)

#define SCAN_ITVL_MS (30)
#define SCAN_WINDOS_MS (30)

#define DET_TIME_SUB_MS (100)

#define DEV_DEL_TIME_OUT_LONG_MS (3000)
#define DEV_DEL_TIME_OUT_SHORT_MS (2000)

enum {
    VOL_UNIT_10 = 1,
    VOL_UNIT_100 = 2,
};

enum {
    VOL_MULTI_10 = 10,
    VOL_MULTI_100 = 100,
};

typedef struct {
    bool need_cache_adv;
    bool stack_inited;
    bool det_timer_started;
    bool wakeup_det_started;
    uint8_t own_addr_type;
    uint8_t vol_unit;
    uint8_t local_priority;
    float local_volume;
    uint8_t my_priority_to_compare;
    float my_volume_to_compare;
    joyinside_timer_t *det_timer;
    joyinside_timer_t *del_timer;
    det_result_cb_t cb;
} prox_wake_params_t;

static prox_wake_params_t wake_params;

/* BLE存储配置初始化 */
void ble_store_config_init(void);

static bool get_volume(uint8_t unit, const uint8_t *val, float *volume)
{
    if (unit < VOL_UNIT_10 || unit > VOL_UNIT_100) {
        return false;
    }

    int multi = (unit == VOL_UNIT_10)? VOL_MULTI_10 : VOL_MULTI_100;
    /* 从大端序读取4字节 int32_t */
    int32_t raw_val = (int32_t)(
        ((uint32_t)val[0] << 24) |
        ((uint32_t)val[1] << 16) |
        ((uint32_t)val[2] << 8)  |
        ((uint32_t)val[3])
    );
    /* 除以倍数还原float, 用double做除法避免精度损失 */
    *volume = (float)((double)raw_val / multi);

    return true;
}

static int start_dev_del_timer(uint64_t to_ms)
{
    int rc = joyinside_timer_reset(s_prox_udp_params.del_timer, to_ms);
    if (rc == 0) {
        joyinside_log_info("dev del timer started\n");
    } else {
        joyinside_log_err("Start dev del timer failed, rc:%d.\n", rc);
    }

    return rc;
}

#define PRIORITY_IDX (0)
#define VOL_UNIT_IDX (1)
#define VOL_VAL_IDX (2)
static void parse_nge_msg(const uint8_t *mac, const uint8_t *data, uint8_t len)
{
    joyinside_log_info("recv nge data\n");
    if (!wake_params.need_cache_adv) {
        joyinside_log_err("invalid state\n");
        return;
    }

    if (len == NEG_MSG_DATA_LEN) {
        float volume;
        if (!get_volume(data[VOL_UNIT_IDX], (data + VOL_VAL_IDX), &volume)) {
            joyinside_log_err("get volume failed\n");
            return;
        }
        joyinside_log_info("get volume:%.2f\n", volume);

        prox_wakeup_ble_dev_t *dev = prox_wakeup_ble_dev_add(mac, data[PRIORITY_IDX], volume);
        if (!dev) {
            joyinside_log_err("add prox dev failed\n");
            return;
        }

        start_dev_del_timer(DEV_DEL_TIME_OUT_LONG_MS);
    }
}

static void parse_msg(const uint8_t *mac, uint8_t type, const uint8_t *data, uint8_t len)
{
    switch (type)
    {
        case NGE_MSG_ID:
            parse_nge_msg(mac, data, len);
            break;
        
        default:
            break;
    }
}

static void parse_adv_data(const uint8_t *mac, const uint8_t *adv_data, uint8_t len)
{
    if (!adv_data || len < MIN_MSG_LEN) {
        return;
    }

    if (((uint16_t)adv_data[ADV_UUID_LSB_IDX] | ((uint16_t)adv_data[ADV_UUID_MSB_IDX] << 8)) != SVC_UUID) {
        return;
    }

    joyinside_log_info("recv prox adv data\n");
    parse_msg(mac, adv_data[ADV_MSG_ID_IDX], (adv_data + ADV_MSG_DATA_IDX), (len - MSG_EXTRA_COST));
}

static int ble_client_gap_event_cb(struct ble_gap_event *event, void *arg)
{
    switch (event->type) 
    {
        case BLE_GAP_EVENT_DISC:
        {
            if (event->disc.event_type == BLE_HCI_ADV_RPT_EVTYPE_SCAN_IND) {
                parse_adv_data(event->disc.addr.val, event->disc.data, event->disc.length_data);
            }
        }
        
        default:
            break;
    }

    return 0;
}

static int ble_server_gap_event_cb(struct ble_gap_event *event, void *arg)
{
    switch (event->type) 
    {
        case BLE_GAP_EVENT_ADV_COMPLETE:
            joyinside_log_info("adv stopped\n");
            return 0;

        default:
            return 0;
    }
}

void start_scan(uint8_t own_addr_type)
{
    struct ble_gap_disc_params disc_params;

    /* Tell the controller to filter duplicates; we don't want to process
     * repeated advertisements from the same device.
     */
    disc_params.filter_duplicates = 1;

    /**
     * Perform a passive scan.  I.e., don't send follow-up scan requests to
     * each advertiser.
     */
    disc_params.passive = 1;

    /* Use defaults for the rest of the parameters. */
    disc_params.itvl = BLE_GAP_SCAN_ITVL_MS(SCAN_ITVL_MS);
    disc_params.window = BLE_GAP_SCAN_ITVL_MS(SCAN_WINDOS_MS);
    disc_params.filter_policy = 0;
    disc_params.limited = 0;

    int rc = ble_gap_disc(own_addr_type, BLE_HS_FOREVER, &disc_params, ble_client_gap_event_cb, NULL);
    if (rc != 0) {
        joyinside_log_err("Error initiating GAP discovery procedure; rc=%d\n", rc);
        return;
    }

    joyinside_log_info("start scan success\n");
}

/**
 * NimBLE同步回调函数
 * 当NimBLE主机同步完成后调用
 */
static void nimble_on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    assert(rc == 0);

    /* 确定广播时使用的地址类型（暂不使用隐私保护） */
    rc = ble_hs_id_infer_auto(0, &wake_params.own_addr_type);
    if (rc != 0) {
        joyinside_log_err("ble_hs_id_infer_auto failed; rc=%d\n", rc);
        return;
    }
   
    /* 同时启动server广播和client扫描 */
    start_scan(wake_params.own_addr_type);
}

/**
 * NimBLE主机任务
 * @param param 任务参数（未使用）
 */
static void nimble_host_task(void *param)
{
    joyinside_log_info("NimBLE host start\n");
    /* 此函数只有在调用nimble_port_stop()时才会返回 */
    nimble_port_run();

    joyinside_log_info("NimBLE host stop\n");
    nimble_port_freertos_deinit();
}

static int ble_stack_init(void)
{
    if (wake_params.stack_inited) {
        joyinside_log_err("ble stack already inited.\n");
        return 0;
    }

    /* 初始化NimBLE端口 */
    nimble_port_init();
    /* 初始化NimBLE主机配置 */
    ble_hs_cfg.sync_cb = nimble_on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    /* 初始化GAP和GATT服务 */
    ble_svc_gap_init();
    ble_svc_gatt_init();

    /* 初始化存储配置 */
    ble_store_config_init();

    /* 启动NimBLE主机任务 */
    nimble_port_freertos_init(nimble_host_task);

    wake_params.stack_inited = true;

    joyinside_log_info("NimBLE has completed startup\n");

    return 0;
}

static int ble_stack_deinit(void)
{
    if (!wake_params.stack_inited) {
        joyinside_log_err("ble stack already deinited.\n");
        return 0;
    }

    nimble_port_stop();
    nimble_port_deinit();

    wake_params.stack_inited = false;

    return 0;
}

static void get_wakeup_dev(prox_wakeup_ble_dev_t *dev, void *arg)
{
    uint32_t *count = (uint32_t*)arg;
    joyinside_log_info("dev volume:%.2f, priority:%d", dev->volume, dev->priority);

    // 先比较volume
    if (wake_params.my_volume_to_compare > dev->volume) {
        return;
    } else if (wake_params.my_volume_to_compare < dev->volume) {
        *count += 1;
        return;
    }

    // volume相同，比较priority
    if (wake_params.my_priority_to_compare > dev->priority) {
        return;
    } else if (wake_params.my_priority_to_compare < dev->priority) {
        *count += 1;
        return;
    }

    // volume和priority都相同，认为本地节点最大
}

static bool need_local_need_wakeup(void)
{
    uint32_t count = 0;
    prox_wakeup_ble_dev_foreach(get_wakeup_dev, &count);
    return (count == 0);
}

static int send_adv(const uint8_t *adv, uint8_t len, int32_t duration)
{
    struct ble_gap_adv_params adv_params;

    int rc = ble_gap_adv_set_data(adv, len);
    if (rc != 0) {
        joyinside_log_err("set adv data failed, rc:%d.\n", rc);
        return rc;
    }

    joyinside_log_info("send nge adv data\n");
    /* 开始广播 */
    memset(&adv_params, 0, sizeof adv_params);
    adv_params.conn_mode = BLE_GAP_CONN_MODE_NON;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_LTD;
    adv_params.itvl_min = BLE_GAP_ADV_ITVL_MS(ADV_ITVL_MS);
    adv_params.itvl_max = BLE_GAP_ADV_ITVL_MS(ADV_ITVL_MS);
    rc = ble_gap_adv_start(wake_params.own_addr_type, NULL, ADV_DURATION_MS(duration),
                           &adv_params, ble_server_gap_event_cb, NULL);
    if (rc != 0) {
        joyinside_log_err("ble_gap_adv_start failed, rc=%d\n", rc);
        return rc;
    }
    joyinside_log_info("adv started\n");
    return 0;
}

static void del_timer_cb(joyinside_timer_t *, void *)
{
    joyinside_log_info("dev del timer timeout\n");
    prox_wakeup_ble_dev_del_all();
}

static void wakeup_det_timer_cb(joyinside_timer_t *, void *)
{
    joyinside_log_info("det timer timeout, my volume:%.2f, priority:%d\n", wake_params.my_volume_to_compare, wake_params.my_priority_to_compare);

    wake_params.det_timer_started = false;
    if (wake_params.cb) {
        wake_params.cb(need_local_need_wakeup());
    }

    prox_wakeup_ble_dev_del_all();

    start_dev_del_timer(DEV_DEL_TIME_OUT_SHORT_MS);
}

static float float_round(float value, int multi)
{
    double scaled = (double)value * multi;

    /* 四舍五入: 对正数+0.5取整, 对负数-0.5取整 */
    int64_t rounded;
    if (scaled >= 0) {
        rounded = (int64_t)(scaled + 0.5);
    } else {
        rounded = (int64_t)(scaled - 0.5);
    }

    /* 除以倍数还原, 用double做除法避免精度损失 */
    return (float)((double)rounded / multi);
}

static uint8_t get_nge_data(uint8_t *data)
{
    uint8_t *p = data;
    int multi = wake_params.vol_unit == PROX_VOL_UNIT_TYPE_10? VOL_MULTI_10 : VOL_MULTI_100;

    /*
     * 用double运算保证精度:
     *   1. 乘以倍数
     *   2. 四舍五入: +0.5后取整(正数), 负数则-0.5后取整
     *   3. 钳位到int32_t范围
     *   4. 大端序写入4字节
     */
    double scaled = (double)wake_params.local_volume * multi;

    /* 四舍五入: 对正数+0.5取整, 对负数-0.5取整 */
    int64_t rounded;
    if (scaled >= 0) {
        rounded = (int64_t)(scaled + 0.5);
    } else {
        rounded = (int64_t)(scaled - 0.5);
    }

    /* 钳位到 int32_t 范围 */
    if (rounded > INT32_MAX) {
        rounded = INT32_MAX;
    } else if (rounded < INT32_MIN) {
        rounded = INT32_MIN;
    }

    int32_t raw_val = (int32_t)rounded;

    *p++ = wake_params.local_priority;
    *p++ = wake_params.vol_unit;
    *p++ = (uint8_t)((raw_val >> 24) & 0xFF);
    *p++ = (uint8_t)((raw_val >> 16) & 0xFF);
    *p++ = (uint8_t)((raw_val >> 8) & 0xFF);
    *p++ = (uint8_t)(raw_val & 0xFF);

    wake_params.my_priority_to_compare = wake_params.local_priority;
    wake_params.my_volume_to_compare = float_round(wake_params.local_volume, multi);
    joyinside_log_info("cache volume:%.2f of udp send\n", wake_params.my_volume_to_compare);

    return (p - data);
}

#define NEG_MSG_LEN (11)
static int send_nge_msg(int32_t duration)
{
    uint8_t adv[NEG_MSG_LEN];
    uint8_t *p = adv;

    //adv len field
    *p++ = NEG_MSG_LEN - 1;
    //adv type field
    *p++ = ADV_TYPE_SVC_UUID;
    //LSB of 16 bit UUID field
    *p++ = (uint8_t)SVC_UUID;
    //MSB of 16 bit UUID field
    *p++ = (uint8_t)(SVC_UUID >> 8);
    //type of neg msg
    *p++ = NGE_MSG_ID;

    p += get_nge_data(p);

    return send_adv(adv, (p - adv), duration);
}

int prox_wakeup_ble_init(void)
{
    wake_params.det_timer = joyinside_timer_create("wake_det", 0, wakeup_det_timer_cb, NULL);
    if (!wake_params.det_timer) {
        joyinside_log_err("Create prox wakeup det timer failed.\n");
        return -1;
    }

    wake_params.del_timer = joyinside_timer_create("del_dev", 0, del_timer_cb, NULL);
    if (!wake_params.del_timer) {
        joyinside_log_err("Create prox wakeup dev del timer failed.\n");
        return -1;
    }

    return prox_wakeup_mic_init();
}

int prox_wakeup_ble_start(void)
{
    if (wake_params.wakeup_det_started) {
        return 0;
    }
    joyinside_log_info("wakeup ble start detect\n");
    wake_params.wakeup_det_started = true;
    wake_params.need_cache_adv = true;
    wake_params.local_volume = 0.0f;
    return ble_stack_init();
}

int prox_wakeup_ble_stop(void)
{
    if (!wake_params.wakeup_det_started) {
        return 0;
    }
    joyinside_log_info("stop wakeup ble detect\n");
    wake_params.wakeup_det_started = false;
    wake_params.need_cache_adv = false;
    prox_wakeup_ble_dev_del_all();
    return ble_stack_deinit();
}

#define ALPHA (0.4)
float get_filtered_volume(float cur_volume, float new_volume)
{
    if (cur_volume == 0) {
        return new_volume;
    } else {
        return (ALPHA * new_volume + (1 - ALPHA) * cur_volume);
    }
}

#define MAX_RAND_SCORE (10)
void prox_wakeup_ble_set_local_volume(int vol_unit, int dev_type, bool net_avai, float volume)
{
    uint8_t score = 0;
    switch (dev_type)
    {
        case PROX_DEV_TYPE_S3_MODULE:
            score += DEV_TYPE_S3_SCORE;
            break;
        
        case PROX_DEV_TYPE_P2:
            score += DEV_TYPE_P2_SCORE;
            break;

        case PROX_DEV_TYPE_P5:
            score += DEV_TYPE_P5_SCORE;
            break;
        default:
            break;
    }

    score += net_avai? NET_AVAI_SCORE : 0;
    score += (random() % MAX_RAND_SCORE + 1);      //1-10

    wake_params.local_priority = score;
    wake_params.local_volume = volume;
    wake_params.vol_unit = vol_unit;
}

int prox_wakeup_ble_start_det_window(det_result_cb_t cb)
{
    joyinside_log_info("start det window\n");
    if (wake_params.det_timer_started) {
        joyinside_log_err("Prox wakeup timer already started.\n");
        return -1;
    }

    uint64_t to_ms = (prox_wakeup_ble_dev_get_cnt() > 0)? (PROX_WAKEUP_DET_WINDOW_MS - DET_TIME_SUB_MS) : PROX_WAKEUP_DET_WINDOW_MS;
    joyinside_log_info("det window:%d ms\n", to_ms);

    wake_params.cb = cb;
    int rc = joyinside_timer_start(wake_params.det_timer, to_ms);
    if (rc == 0) {
        wake_params.det_timer_started = true;
        joyinside_log_info("det timer started\n");
    } else {
        joyinside_log_err("Start det timer failed, rc:%d.\n", rc);
        return -1;
    }

    return send_nge_msg(to_ms);
}
