/*
 * 移植自 v1.6.0 main/prox_wakeup/ble 的 BLE 广播/扫描仲裁通道。
 * 线协议保持不变：16 位服务 UUID 0xA870，服务数据载荷为
 * {优先级:1B, 音量单位:1B, 音量:int32 大端}，仲裁窗口 1000 ms。
 *
 * 相比 v1.6.0 的修正：设备清理定时器改用本模块实例；不再自行启动会与
 * svc_ble 冲突的 NimBLE 主机，仅在主机已运行时启用通道。
 */
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include <esp_random.h>

#include "host/ble_gap.h"
#include "host/ble_hs.h"

#include "joyinside_log.h"
#include "joyinside_timer.h"
#include "prox_wakeup_ble.h"
#include "prox_wakeup_ble_dev.h"

static const char *TAG = "pw_ble";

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

/* 校验单位并将大端定点值换算为音量。 */
static bool get_volume(uint8_t unit, const uint8_t *val, float *volume)
{
    if (unit < PROX_VOL_UNIT_TYPE_10 || unit > PROX_VOL_UNIT_TYPE_100) {
        return false;
    }

    int multi = (unit == PROX_VOL_UNIT_TYPE_10) ? VOL_MULTI_10 : VOL_MULTI_100;
    /* 将大端 int32 还原后按单位倍率转换为浮点值。 */
    int32_t raw_val = (int32_t)(
        ((uint32_t)val[0] << 24) |
        ((uint32_t)val[1] << 16) |
        ((uint32_t)val[2] << 8)  |
        ((uint32_t)val[3])
    );
    *volume = (float)((double)raw_val / multi);

    return true;
}

/* 重置设备清理定时器并返回执行结果。 */
static int start_dev_del_timer(uint64_t to_ms)
{
    int rc = joyinside_timer_reset(wake_params.del_timer, to_ms);
    if (rc != 0) {
        joyinside_log_err(TAG, "Start dev del timer failed, rc:%d.\n", rc);
    }

    return rc;
}

#define PRIORITY_IDX (0)
#define VOL_UNIT_IDX (1)
#define VOL_VAL_IDX (2)
/* 校验接收状态与协商消息长度。 */
static void parse_nge_msg(const uint8_t *mac, const uint8_t *data, uint8_t len)
{
    joyinside_log_debug(TAG, "recv nge data\n");
    if (!wake_params.need_cache_adv) {
        joyinside_log_err(TAG, "invalid state\n");
        return;
    }

    if (len == NEG_MSG_DATA_LEN) {
        float volume;
        if (!get_volume(data[VOL_UNIT_IDX], (data + VOL_VAL_IDX), &volume)) {
            joyinside_log_err(TAG, "get volume failed\n");
            return;
        }
        joyinside_log_debug(TAG, "get volume:%.2f\n", volume);

        prox_wakeup_ble_dev_t *dev = prox_wakeup_ble_dev_add(mac, data[PRIORITY_IDX], volume);
        if (!dev) {
            joyinside_log_err(TAG, "add prox dev failed\n");
            return;
        }

        start_dev_del_timer(DEV_DEL_TIME_OUT_LONG_MS);
    }
}

/* 按消息类型分派 BLE 广播载荷。 */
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

/* 校验服务标识并解析邻近唤醒广播。 */
static void parse_adv_data(const uint8_t *mac, const uint8_t *adv_data, uint8_t len)
{
    if (!adv_data || len < MIN_MSG_LEN) {
        return;
    }

    if (((uint16_t)adv_data[ADV_UUID_LSB_IDX] | ((uint16_t)adv_data[ADV_UUID_MSB_IDX] << 8)) != SVC_UUID) {
        return;
    }

    joyinside_log_debug(TAG, "recv prox adv data\n");
    parse_msg(mac, adv_data[ADV_MSG_ID_IDX], (adv_data + ADV_MSG_DATA_IDX), (len - MSG_EXTRA_COST));
}

/* 处理扫描事件并提取广播数据。 */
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

/* 处理广播完成事件。 */
static int ble_server_gap_event_cb(struct ble_gap_event *event, void *arg)
{
    switch (event->type)
    {
        case BLE_GAP_EVENT_ADV_COMPLETE:
            joyinside_log_debug(TAG, "adv stopped\n");
            return 0;

        default:
            return 0;
    }
}

/* 配置并启动持续被动扫描。 */
static void start_scan(uint8_t own_addr_type)
{
    struct ble_gap_disc_params disc_params;

    disc_params.filter_duplicates = 1;
    disc_params.passive = 1;
    disc_params.itvl = BLE_GAP_SCAN_ITVL_MS(SCAN_ITVL_MS);
    disc_params.window = BLE_GAP_SCAN_ITVL_MS(SCAN_WINDOS_MS);
    disc_params.filter_policy = 0;
    disc_params.limited = 0;

    int rc = ble_gap_disc(own_addr_type, BLE_HS_FOREVER, &disc_params, ble_client_gap_event_cb, NULL);
    if (rc != 0) {
        joyinside_log_err(TAG, "Error initiating GAP discovery procedure; rc=%d\n", rc);
        return;
    }

    joyinside_log_debug(TAG, "start scan success\n");
}

/* 接入 svc_ble/nimble_app 已启动的 NimBLE 主机并启动扫描；主机未启动时
 * 返回 -1 并保持通道关闭。不可用 ble_hs_is_enabled() 探测：主机从未初始化时
 * 会触发 LoadProhibited。ble_hs_cfg 为零初始化全局量，因此可在任意状态安全读取
 * 由 nimble_app_start 设置的 sync_cb。 */
static int ble_stack_init(void)
{
    if (wake_params.stack_inited) {
        return 0;
    }

    if (ble_hs_cfg.sync_cb == NULL) {
        return -1;
    }

    int rc = ble_hs_id_infer_auto(0, &wake_params.own_addr_type);
    if (rc != 0) {
        joyinside_log_err(TAG, "ble_hs_id_infer_auto failed; rc=%d\n", rc);
        return -1;
    }

    start_scan(wake_params.own_addr_type);

    wake_params.stack_inited = true;
    joyinside_log_debug(TAG, "prox wakeup BLE channel attached\n");
    return 0;
}

/* 比较本机与邻近设备的音量和优先级。 */
static void get_wakeup_dev(prox_wakeup_ble_dev_t *dev, void *arg)
{
    uint32_t *count = (uint32_t *)arg;
    joyinside_log_debug(TAG, "dev volume:%.2f, priority:%d", dev->volume, dev->priority);

    /* 先比较音量，再比较优先级。 */
    if (wake_params.my_volume_to_compare > dev->volume) {
        return;
    } else if (wake_params.my_volume_to_compare < dev->volume) {
        *count += 1;
        return;
    }

    if (wake_params.my_priority_to_compare > dev->priority) {
        return;
    } else if (wake_params.my_priority_to_compare < dev->priority) {
        *count += 1;
        return;
    }

    /* 音量和优先级均相同时由本机胜出。 */
}

/* 遍历邻近设备并判断本机是否胜出。 */
static bool need_local_need_wakeup(void)
{
    uint32_t count = 0;
    prox_wakeup_ble_dev_foreach(get_wakeup_dev, &count);
    return (count == 0);
}

/* 单行输出本窗口内所有设备：先本机，后各邻近设备，用于人工验证。 */
typedef struct {
    char buf[256];
    int  len;
} prox_dump_t;

/* 将设备仲裁信息追加到日志缓冲区。 */
static void dump_wakeup_dev(prox_wakeup_ble_dev_t *dev, void *arg)
{
    prox_dump_t *d = (prox_dump_t *)arg;
    int n = snprintf(d->buf + d->len, sizeof(d->buf) - (size_t)d->len,
                     " [%02x:%02x:%02x:%02x:%02x:%02x vol=%.2f pri=%d]",
                     dev->mac[5], dev->mac[4], dev->mac[3], dev->mac[2], dev->mac[1], dev->mac[0],
                     dev->volume, dev->priority);
    if (n > 0) {
        d->len += n;
    }
}

/* 设置广播数据并启动限时广播。 */
static int send_adv(const uint8_t *adv, uint8_t len, int32_t duration)
{
    struct ble_gap_adv_params adv_params;

    int rc = ble_gap_adv_set_data(adv, len);
    if (rc != 0) {
        joyinside_log_err(TAG, "set adv data failed, rc:%d.\n", rc);
        return rc;
    }

    joyinside_log_debug(TAG, "send nge adv data\n");
    memset(&adv_params, 0, sizeof adv_params);
    adv_params.conn_mode = BLE_GAP_CONN_MODE_NON;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_LTD;
    adv_params.itvl_min = BLE_GAP_ADV_ITVL_MS(ADV_ITVL_MS);
    adv_params.itvl_max = BLE_GAP_ADV_ITVL_MS(ADV_ITVL_MS);
    rc = ble_gap_adv_start(wake_params.own_addr_type, NULL, ADV_DURATION_MS(duration),
                           &adv_params, ble_server_gap_event_cb, NULL);
    if (rc != 0) {
        joyinside_log_err(TAG, "ble_gap_adv_start failed, rc=%d\n", rc);
        return rc;
    }
    joyinside_log_debug(TAG, "adv started\n");
    return 0;
}

/* 清空过期的 BLE 邻近设备。 */
static void del_timer_cb(joyinside_timer_t *, void *)
{
    prox_wakeup_ble_dev_del_all();
}

/* 汇总仲裁结果、回调并清理本轮设备。 */
static void wakeup_det_timer_cb(joyinside_timer_t *, void *)
{
    joyinside_log_debug(TAG, "det timer timeout, my volume:%.2f, priority:%d\n",
                       wake_params.my_volume_to_compare, wake_params.my_priority_to_compare);

    /* 输出本机及本轮参与仲裁的全部邻近设备。 */
    prox_dump_t dump = {0};
    prox_wakeup_ble_dev_foreach(dump_wakeup_dev, &dump);
    joyinside_log_info(TAG, "arbitration: local vol=%.2f pri=%d | peers:%s",
                       wake_params.my_volume_to_compare,
                       wake_params.my_priority_to_compare,
                       dump.len ? dump.buf : " (none)");

    wake_params.det_timer_started = false;
    if (wake_params.cb) {
        wake_params.cb(need_local_need_wakeup());
    }

    prox_wakeup_ble_dev_del_all();

    start_dev_del_timer(DEV_DEL_TIME_OUT_SHORT_MS);
}

/* 按指定倍率对浮点值四舍五入。 */
static float float_round(float value, int multi)
{
    double scaled = (double)value * multi;

    int64_t rounded;
    if (scaled >= 0) {
        rounded = (int64_t)(scaled + 0.5);
    } else {
        rounded = (int64_t)(scaled - 0.5);
    }

    return (float)((double)rounded / multi);
}

/* 编码本机优先级与音量协商数据。 */
static uint8_t get_nge_data(uint8_t *data)
{
    uint8_t *p = data;
    int multi = wake_params.vol_unit == PROX_VOL_UNIT_TYPE_10 ? VOL_MULTI_10 : VOL_MULTI_100;

    /* 四舍五入并限制到 int32 范围后按大端编码。 */
    double scaled = (double)wake_params.local_volume * multi;

    int64_t rounded;
    if (scaled >= 0) {
        rounded = (int64_t)(scaled + 0.5);
    } else {
        rounded = (int64_t)(scaled - 0.5);
    }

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
    joyinside_log_info(TAG, "send vol:%.2f\n", wake_params.my_volume_to_compare);

    return (p - data);
}

#define NEG_MSG_LEN (11)
/* 组装并发送 BLE 协商广播。 */
static int send_nge_msg(int32_t duration)
{
    uint8_t adv[NEG_MSG_LEN];
    uint8_t *p = adv;

    /* 广播数据长度。 */
    *p++ = NEG_MSG_LEN - 1;
    /* 广播数据类型。 */
    *p++ = ADV_TYPE_SVC_UUID;
    /* 16 位 UUID 低字节。 */
    *p++ = (uint8_t)SVC_UUID;
    /* 16 位 UUID 高字节。 */
    *p++ = (uint8_t)(SVC_UUID >> 8);
    /* 协商消息类型。 */
    *p++ = NGE_MSG_ID;

    p += get_nge_data(p);

    return send_adv(adv, (p - adv), duration);
}

/* 创建定时器并初始化 BLE 设备表。 */
int prox_wakeup_ble_init(void)
{
    wake_params.det_timer = joyinside_timer_create("wake_det", 0, wakeup_det_timer_cb, NULL);
    if (!wake_params.det_timer) {
        joyinside_log_err(TAG, "Create prox wakeup det timer failed.\n");
        return -1;
    }

    wake_params.del_timer = joyinside_timer_create("del_dev", 0, del_timer_cb, NULL);
    if (!wake_params.del_timer) {
        joyinside_log_err(TAG, "Create prox wakeup dev del timer failed.\n");
        return -1;
    }

    return prox_wakeup_ble_dev_init();
}

/* 接入 BLE 栈并开启邻近唤醒检测。 */
int prox_wakeup_ble_start(void)
{
    if (wake_params.wakeup_det_started) {
        return 0;
    }

    if (ble_stack_init() != 0) {
        return -1;
    }

    joyinside_log_debug(TAG, "wakeup ble start detect\n");
    wake_params.wakeup_det_started = true;
    wake_params.need_cache_adv = true;
    wake_params.local_volume = 0.0f;
    return 0;
}

/* 停止扫描并清理 BLE 检测状态。 */
int prox_wakeup_ble_stop(void)
{
    if (!wake_params.wakeup_det_started) {
        return 0;
    }
    joyinside_log_debug(TAG, "stop wakeup ble detect\n");
    wake_params.wakeup_det_started = false;
    wake_params.need_cache_adv = false;
    (void)ble_gap_disc_cancel();
    prox_wakeup_ble_dev_del_all();
    wake_params.stack_inited = false;
    return 0;
}

#define MAX_RAND_SCORE (10)
/* 计算本机优先级并保存音量参数。 */
void prox_wakeup_ble_set_local_volume(int vol_unit, int dev_type, bool net_avai, float volume)
{
    uint8_t score = 0;
    switch (dev_type)
    {
        case PROX_DEV_TYPE_S3_MODULE:
        case PROX_DEV_TYPE_S3_2:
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

    score += net_avai ? NET_AVAI_SCORE : 0;
    score += (esp_random() % MAX_RAND_SCORE + 1);      /* 1-10 */

    wake_params.local_priority = score;
    wake_params.local_volume = volume;
    wake_params.vol_unit = vol_unit;
}

/* 启动仲裁窗口并广播本机数据。 */
int prox_wakeup_ble_start_det_window(det_result_cb_t cb)
{
    joyinside_log_debug(TAG, "start det window\n");
    if (wake_params.det_timer_started) {
        joyinside_log_err(TAG, "Prox wakeup timer already started.\n");
        return -1;
    }

    uint64_t to_ms = (prox_wakeup_ble_dev_get_cnt() > 0) ? (PROX_WAKEUP_BLE_DET_WINDOW_MS - DET_TIME_SUB_MS) : PROX_WAKEUP_BLE_DET_WINDOW_MS;
    joyinside_log_debug(TAG, "det window:%u ms\n", (unsigned)to_ms);

    wake_params.cb = cb;
    int rc = joyinside_timer_start(wake_params.det_timer, to_ms);
    if (rc == 0) {
        wake_params.det_timer_started = true;
    } else {
        joyinside_log_err(TAG, "Start det timer failed, rc:%d.\n", rc);
        return -1;
    }

    return send_nge_msg(to_ms);
}
