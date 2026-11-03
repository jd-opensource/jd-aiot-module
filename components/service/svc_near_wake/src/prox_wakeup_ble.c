/* ====================== 邻近唤醒 BLE 通道 框架卡 ======================
 * 职责：本机广播自己的优先级和音量，同时收邻近设备广播，窗口结束时判本机是否胜出
 *
 *   来源（入口 4）                  关键链路（本模块）                    去向（出口 4）
 * ① 上层调用 ─┬─► ble_stack_init ─► start_scan ────────────────────────► BLE 扫描
 *             ├─► start_det_window ─► send_nge_msg ─► send_adv ────────► BLE 广播
 *             └─► stop ─► ble_gap_disc_cancel、清空设备表 ──────────────► BLE 扫描、设备表
 * ② BLE 扫描事件 ─► ble_client_gap_event_cb ─► parse_adv_data ─► parse_msg ─► 设备表
 * ③ 仲裁窗口超时 ─► wakeup_det_timer_cb ─[已注册结果回调]─► 裁决结果回调
 * ④ 设备清理超时 ─► del_timer_cb ─► 清空设备表 ─────────────────────────► 设备表
 *
 * [前置条件] BLE 主机由 svc_ble 启动并注册同步回调，本通道只接入、不启动主机；
 *            只解析服务 UUID 0xA870 的扫描广播
 * 时序：init 建两个定时器 → start 接入主机并开扫描 → start_det_window 广播本机数据
 *       → 收邻近广播 → 窗口超时算胜负 → 回调上层 → 清空设备表
 * 文件职责：prox_wakeup_ble.c 广播/扫描与仲裁 | prox_wakeup_ble_dev.c 设备表
 * ==================================================================== */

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

/* 日志模块标签。 */
static const char *TAG = "pw_ble";

#define ADV_TYPE_SVC_UUID           (0x16)
#define SVC_UUID                    (0xA870)

#define NGE_MSG_ID                  (0x10)

#define MIN_MSG_LEN                 (5)
#define NEG_MSG_DATA_LEN            (6)

/* 本机协商广播报文长度：1B 长度字段 + 载荷。 */
#define NEG_MSG_LEN                 (11)

#define ADV_LEN_IDX                 (0)
#define ADV_TYPE_IDX                (1)
#define ADV_UUID_LSB_IDX            (2)
#define ADV_UUID_MSB_IDX            (3)
#define ADV_MSG_ID_IDX              (4)
#define ADV_MSG_DATA_IDX            (5)
#define MSG_EXTRA_COST              (5)

#define PRIORITY_IDX                (0)
#define VOL_UNIT_IDX                (1)
#define VOL_VAL_IDX                 (2)

#define DEV_TYPE_S3_SCORE           (20)
#define DEV_TYPE_P2_SCORE           (30)
#define DEV_TYPE_P5_SCORE           (40)

#define NET_AVAI_SCORE              (40)

#define MAX_RAND_SCORE              (10)

#define ADV_DURATION_MS(duration)   (duration - 20)
#define ADV_ITVL_MS                 (20)

#define SCAN_ITVL_MS                (30)
#define SCAN_WINDOS_MS              (30)

#define DET_TIME_SUB_MS             (100)

#define DEV_DEL_TIME_OUT_LONG_MS    (3000)
#define DEV_DEL_TIME_OUT_SHORT_MS   (2000)

enum
{
    VOL_MULTI_10 = 10,
    VOL_MULTI_100 = 100,
};

typedef struct
{
    bool need_cache_adv;            /* 是否缓存收到的邻近设备广播。 */
    bool stack_inited;              /* 是否已接入 BLE 主机。 */
    bool det_timer_started;         /* 仲裁窗口定时器是否已启动。 */
    bool wakeup_det_started;        /* 邻近唤醒检测是否已启动。 */
    uint8_t own_addr_type;          /* 本机 BLE 地址类型。 */
    uint8_t vol_unit;               /* 本机音量定点单位。 */
    uint8_t local_priority;         /* 本机仲裁优先级。 */
    float local_volume;             /* 本机原始音量。 */
    uint8_t my_priority_to_compare; /* 本轮参与比较的本机优先级。 */
    float my_volume_to_compare;     /* 本轮参与比较的本机量化音量。 */
    joyinside_timer_t *det_timer;   /* 仲裁窗口定时器。 */
    joyinside_timer_t *del_timer;   /* 邻近设备清理定时器。 */
    det_result_cb_t cb;             /* 仲裁结果回调。 */
} prox_wake_params_t;

/* 单行输出本窗口内所有设备：先本机，后各邻近设备，用于人工验证。 */
typedef struct
{
    char buf[256];  /* 仲裁日志文本缓冲区。 */
    int  len;       /* 缓冲区内已写入长度。 */
} prox_dump_t;

/* 邻近唤醒 BLE 通道运行参数。 */
static prox_wake_params_t wake_params;

/**
 * @brief 校验音量单位并将大端定点值换算为浮点音量。
 * @param unit 音量定点单位。
 * @param val 四字节大端音量值。
 * @param volume 输出换算后的音量。
 * @return 单位有效返回 true，否则返回 false。
 */
static bool get_volume(uint8_t unit, const uint8_t *val, float *volume)
{
    /* 音量单位低于最小值或高于最大值时拒绝解析。 */
    if (unit < PROX_VOL_UNIT_TYPE_10 || unit > PROX_VOL_UNIT_TYPE_100)
    {
        return false;
    }

    /* 音量定点换算倍率。 */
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

/* 功能：重置设备清理定时器；参数 to_ms：超时时长（毫秒）；返回：定时器重置结果。 */
static int start_dev_del_timer(uint64_t to_ms)
{
    /* 定时器重置结果。 */
    int rc = joyinside_timer_reset(wake_params.del_timer, to_ms);
    /* 定时器或 BLE 操作失败时记录错误。 */
    if (rc != 0)
    {
        joyinside_log_err(TAG, "Start dev del timer failed, rc:%d.\n", rc);
    }

    return rc;
}

/* 功能：解析协商消息并缓存邻近设备；参数 mac：设备地址，data：消息数据，len：数据长度；返回：无。 */
static void parse_nge_msg(const uint8_t *mac, const uint8_t *data, uint8_t len)
{
    joyinside_log_debug(TAG, "recv nge data\n");
    /* 当前未处于广播缓存阶段时拒绝处理。 */
    if (!wake_params.need_cache_adv)
    {
        joyinside_log_err(TAG, "invalid state\n");
        return;
    }

    /* 数据长度与协商载荷长度一致时才解析。 */
    if (len == NEG_MSG_DATA_LEN)
    {
        /* 解码后的邻近设备音量。 */
        float volume;
        /* 音量单位无效或解码失败时终止处理。 */
        if (!get_volume(data[VOL_UNIT_IDX], (data + VOL_VAL_IDX), &volume))
        {
            joyinside_log_err(TAG, "get volume failed\n");
            return;
        }
        joyinside_log_debug(TAG, "get volume:%.2f\n", volume);

        /* 新增或更新的邻近设备记录。 */
        prox_wakeup_ble_dev_t *dev = prox_wakeup_ble_dev_add(mac, data[PRIORITY_IDX], volume);
        /* 邻近设备记录添加失败时终止处理。 */
        if (!dev)
        {
            joyinside_log_err(TAG, "add prox dev failed\n");
            return;
        }

        start_dev_del_timer(DEV_DEL_TIME_OUT_LONG_MS);
    }
}

/* 功能：按类型分派 BLE 消息；参数 mac：设备地址，type：消息类型，data：消息数据，len：数据长度；返回：无。 */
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

/* 功能：校验并解析邻近唤醒广播；参数 mac：设备地址，adv_data：广播数据，len：数据长度；返回：无。 */
static void parse_adv_data(const uint8_t *mac, const uint8_t *adv_data, uint8_t len)
{
    /* 广播数据为空或长度不足时拒绝解析。 */
    if (!adv_data || len < MIN_MSG_LEN)
    {
        return;
    }

    /* UUID 低、高字节组合后的服务标识不匹配时忽略广播。 */
    if (((uint16_t)adv_data[ADV_UUID_LSB_IDX] | ((uint16_t)adv_data[ADV_UUID_MSB_IDX] << 8)) != SVC_UUID)
    {
        return;
    }

    joyinside_log_debug(TAG, "recv prox adv data\n");
    parse_msg(mac, adv_data[ADV_MSG_ID_IDX], (adv_data + ADV_MSG_DATA_IDX), (len - MSG_EXTRA_COST));
}

/* 功能：处理 BLE 扫描事件；参数 event：GAP 事件，arg：回调上下文（未使用）；返回：固定返回 0。 */
static int ble_client_gap_event_cb(struct ble_gap_event *event, void *arg)
{
    switch (event->type)
    {
        case BLE_GAP_EVENT_DISC:
        {
            /* 收到不可连接扫描广播时解析其数据。 */
            if (event->disc.event_type == BLE_HCI_ADV_RPT_EVTYPE_SCAN_IND)
            {
                parse_adv_data(event->disc.addr.val, event->disc.data, event->disc.length_data);
            }
        }

        default:
            break;
    }

    return 0;
}

/* 功能：处理 BLE 广播事件；参数 event：GAP 事件，arg：回调上下文（未使用）；返回：固定返回 0。 */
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

/* 功能：配置并启动持续被动扫描；参数 own_addr_type：本机地址类型；返回：无。 */
static void start_scan(uint8_t own_addr_type)
{
    /* BLE 扫描参数。 */
    struct ble_gap_disc_params disc_params;

    disc_params.filter_duplicates = 1;
    disc_params.passive = 1;
    disc_params.itvl = BLE_GAP_SCAN_ITVL_MS(SCAN_ITVL_MS);
    disc_params.window = BLE_GAP_SCAN_ITVL_MS(SCAN_WINDOS_MS);
    disc_params.filter_policy = 0;
    disc_params.limited = 0;

    /* 启动扫描的结果。 */
    int rc = ble_gap_disc(own_addr_type, BLE_HS_FOREVER, &disc_params, ble_client_gap_event_cb, NULL);
    /* 定时器或 BLE 操作失败时记录错误。 */
    if (rc != 0)
    {
        joyinside_log_err(TAG, "Error initiating GAP discovery procedure; rc=%d\n", rc);
        return;
    }

    joyinside_log_debug(TAG, "start scan success\n");
}

/* 功能：接入已启动的 NimBLE 主机并开始扫描；参数：无；返回：成功返回 0，失败返回 -1。
 * 主机未启动时
 * 返回 -1 并保持通道关闭。不可用 ble_hs_is_enabled() 探测：主机从未初始化时
 * 会触发 LoadProhibited。ble_hs_cfg 为零初始化全局量，因此可在任意状态安全读取
 * 由 nimble_app_start 设置的 sync_cb。 */
static int ble_stack_init(void)
{
    /* 已接入 BLE 主机时直接返回成功。 */
    if (wake_params.stack_inited)
    {
        return 0;
    }

    /* BLE 主机尚未注册同步回调时保持通道关闭。 */
    if (ble_hs_cfg.sync_cb == NULL)
    {
        return -1;
    }

    /* 推断本机地址类型的结果。 */
    int rc = ble_hs_id_infer_auto(0, &wake_params.own_addr_type);
    /* 定时器或 BLE 操作失败时记录错误。 */
    if (rc != 0)
    {
        joyinside_log_err(TAG, "ble_hs_id_infer_auto failed; rc=%d\n", rc);
        return -1;
    }

    start_scan(wake_params.own_addr_type);

    wake_params.stack_inited = true;
    joyinside_log_debug(TAG, "prox wakeup BLE channel attached\n");
    return 0;
}

/* 功能：比较本机与邻近设备的仲裁值；参数 dev：邻近设备，arg：落败设备计数；返回：无。 */
static void get_wakeup_dev(prox_wakeup_ble_dev_t *dev, void *arg)
{
    /* 仲裁中胜过本机的设备数量。 */
    uint32_t *count = (uint32_t *)arg;
    joyinside_log_debug(TAG, "dev volume:%.2f, priority:%d", dev->volume, dev->priority);

    /* 先比较音量，再比较优先级。 */
    /* 本机音量高于邻近设备时，本机暂时胜出。 */
    if (wake_params.my_volume_to_compare > dev->volume)
    {
        return;
    }
    /* 本机音量低于邻近设备时，记录一个胜过本机的设备。 */
    else if (wake_params.my_volume_to_compare < dev->volume)
    {
        *count += 1;
        return;
    }

    /* 音量相同且本机优先级更高时，本机暂时胜出。 */
    if (wake_params.my_priority_to_compare > dev->priority)
    {
        return;
    }
    /* 音量相同且本机优先级更低时，记录一个胜过本机的设备。 */
    else if (wake_params.my_priority_to_compare < dev->priority)
    {
        *count += 1;
        return;
    }

    /* 音量和优先级均相同时由本机胜出。 */
}

/* 功能：遍历邻近设备并判断本机是否胜出；参数：无；返回：本机胜出返回 true。 */
static bool need_local_need_wakeup(void)
{
    /* 仲裁中胜过本机的设备数量。 */
    uint32_t count = 0;
    prox_wakeup_ble_dev_foreach(get_wakeup_dev, &count);
    return (count == 0);
}

/* 功能：追加设备仲裁日志；参数 dev：邻近设备，arg：日志缓冲区；返回：无。 */
static void dump_wakeup_dev(prox_wakeup_ble_dev_t *dev, void *arg)
{
    /* 仲裁日志缓冲区。 */
    prox_dump_t *d = (prox_dump_t *)arg;
    /* 本次追加的文本长度。 */
    int n = snprintf(d->buf + d->len, sizeof(d->buf) - (size_t)d->len,
                     " [%02x:%02x:%02x:%02x:%02x:%02x vol=%.2f pri=%d]",
                     dev->mac[5], dev->mac[4], dev->mac[3], dev->mac[2], dev->mac[1], dev->mac[0],
                     dev->volume, dev->priority);
    /* 成功生成日志文本时累计已写入长度。 */
    if (n > 0)
    {
        d->len += n;
    }
}

/* 功能：设置数据并启动限时广播；参数 adv：广播数据，len：数据长度，duration：时长；返回：BLE 操作结果。 */
static int send_adv(const uint8_t *adv, uint8_t len, int32_t duration)
{
    /* BLE 广播参数。 */
    struct ble_gap_adv_params adv_params;

    /* BLE 广播操作结果。 */
    int rc = ble_gap_adv_set_data(adv, len);
    /* 定时器或 BLE 操作失败时记录错误。 */
    if (rc != 0)
    {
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
    /* 定时器或 BLE 操作失败时记录错误。 */
    if (rc != 0)
    {
        joyinside_log_err(TAG, "ble_gap_adv_start failed, rc=%d\n", rc);
        return rc;
    }
    joyinside_log_debug(TAG, "adv started\n");
    return 0;
}

/* 功能：清空过期邻近设备；参数一：定时器实例（未使用），参数二：上下文（未使用）；返回：无。 */
static void del_timer_cb(joyinside_timer_t *, void *)
{
    prox_wakeup_ble_dev_del_all();
}

/* 功能：汇总仲裁结果并清理本轮设备；参数一：定时器实例（未使用），参数二：上下文（未使用）；返回：无。 */
static void wakeup_det_timer_cb(joyinside_timer_t *, void *)
{
    joyinside_log_debug(TAG, "det timer timeout, my volume:%.2f, priority:%d\n",
                       wake_params.my_volume_to_compare, wake_params.my_priority_to_compare);

    /* 输出本机及本轮参与仲裁的全部邻近设备。 */
    /* 本轮设备仲裁日志缓冲区。 */
    prox_dump_t dump =
    {
        0
    };
    prox_wakeup_ble_dev_foreach(dump_wakeup_dev, &dump);
    joyinside_log_info(TAG, "arbitration: local vol=%.2f pri=%d | peers:%s",
                       wake_params.my_volume_to_compare,
                       wake_params.my_priority_to_compare,
                       dump.len ? dump.buf : " (none)");

    wake_params.det_timer_started = false;
    /* 已注册结果回调时通知本轮仲裁结果。 */
    if (wake_params.cb)
    {
        wake_params.cb(need_local_need_wakeup());
    }

    prox_wakeup_ble_dev_del_all();

    start_dev_del_timer(DEV_DEL_TIME_OUT_SHORT_MS);
}

/* 功能：按倍率对浮点值四舍五入；参数 value：原值，multi：倍率；返回：舍入后的值。 */
static float float_round(float value, int multi)
{
    /* 应用倍率后的待舍入值。 */
    double scaled = (double)value * multi;

    /* 舍入后的整数值。 */
    int64_t rounded;
    /* 非负值加 0.5 后截断，实现四舍五入。 */
    if (scaled >= 0)
    {
        rounded = (int64_t)(scaled + 0.5);
    }
    /* 负值减 0.5 后截断，实现对称四舍五入。 */
    else
    {
        rounded = (int64_t)(scaled - 0.5);
    }

    return (float)((double)rounded / multi);
}

/* 把应用过倍率的音量四舍五入到整数，并钳到 int32 范围内。 */
static int32_t nge_round_volume(double scaled)
{
    int64_t rounded = 0; /* 舍入后的整数值 */

    /* 非负值加 0.5 后截断，负值减 0.5 后截断，实现对称四舍五入。 */
    if (scaled >= 0)
    {
        rounded = (int64_t)(scaled + 0.5);
    }
    else
    {
        rounded = (int64_t)(scaled - 0.5);
    }

    /* 超出 int32 范围时钳到边界。 */
    if (rounded > INT32_MAX)
    {
        rounded = INT32_MAX;
    }
    else if (rounded < INT32_MIN)
    {
        rounded = INT32_MIN;
    }
    return (int32_t)rounded;
}

/* 功能：编码本机仲裁数据；参数 data：输出缓冲区；返回：编码字节数。 */
static uint8_t get_nge_data(uint8_t *data)
{
    uint8_t *p = data; /* 当前编码写入位置 */
    /* 本机音量定点编码倍率。 */
    int multi = wake_params.vol_unit == PROX_VOL_UNIT_TYPE_10 ? VOL_MULTI_10 : VOL_MULTI_100;
    int32_t raw_val = nge_round_volume((double)wake_params.local_volume * multi); /* 有符号定点音量 */

    /* 第 1 步：按协议顺序写优先级、倍率和 4 字节大端音量。 */
    *p++ = wake_params.local_priority;
    *p++ = wake_params.vol_unit;
    *p++ = (uint8_t)((raw_val >> 24) & 0xFF);
    *p++ = (uint8_t)((raw_val >> 16) & 0xFF);
    *p++ = (uint8_t)((raw_val >> 8) & 0xFF);
    *p++ = (uint8_t)(raw_val & 0xFF);

    /* 第 2 步：记住本机参与比较用的优先级和音量。 */
    wake_params.my_priority_to_compare = wake_params.local_priority;
    wake_params.my_volume_to_compare = float_round(wake_params.local_volume, multi);
    joyinside_log_info(TAG, "send vol:%.2f\n", wake_params.my_volume_to_compare);
    return (uint8_t)(p - data);
}

/* 功能：组装并发送 BLE 协商广播；参数 duration：广播时长；返回：发送结果。 */
static int send_nge_msg(int32_t duration)
{
    /* 完整协商广播数据。 */
    uint8_t adv[NEG_MSG_LEN];
    /* 当前广播数据写入位置。 */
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

/**
 * @brief 创建仲裁窗口定时器并初始化邻近设备表。
 * @return 成功返回 0，失败返回 -1。
 */
int prox_wakeup_ble_init(void)
{
    wake_params.det_timer = joyinside_timer_create("wake_det", 0, wakeup_det_timer_cb, NULL);
    /* 仲裁窗口定时器创建失败时返回错误。 */
    if (!wake_params.det_timer)
    {
        joyinside_log_err(TAG, "Create prox wakeup det timer failed.\n");
        return -1;
    }

    wake_params.del_timer = joyinside_timer_create("del_dev", 0, del_timer_cb, NULL);
    /* 设备清理定时器创建失败时返回错误。 */
    if (!wake_params.del_timer)
    {
        joyinside_log_err(TAG, "Create prox wakeup dev del timer failed.\n");
        return -1;
    }

    return prox_wakeup_ble_dev_init();
}

/**
 * @brief 接入 BLE 栈并开启邻近设备检测。
 * @return 成功返回 0，失败返回 -1。
 */
int prox_wakeup_ble_start(void)
{
    /* 检测已启动时保持当前状态并返回成功。 */
    if (wake_params.wakeup_det_started)
    {
        return 0;
    }

    /* BLE 主机接入失败时返回错误。 */
    if (ble_stack_init() != 0)
    {
        return -1;
    }

    joyinside_log_debug(TAG, "wakeup ble start detect\n");
    wake_params.wakeup_det_started = true;
    wake_params.need_cache_adv = true;
    wake_params.local_volume = 0.0f;
    return 0;
}

/**
 * @brief 停止扫描并清理检测状态。
 * @return 固定返回 0。
 */
int prox_wakeup_ble_stop(void)
{
    /* 检测尚未启动时无需停止。 */
    if (!wake_params.wakeup_det_started)
    {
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

/**
 * @brief 计算并保存本机参与仲裁的优先级与音量。
 * @param vol_unit 音量值的缩放单位。
 * @param dev_type 本机设备类型。
 * @param net_avai 本机网络是否可用。
 * @param volume 本机参与仲裁的音量值。
 */
void prox_wakeup_ble_set_local_volume(int vol_unit, int dev_type, bool net_avai, float volume)
{
    /* 本机仲裁优先级分数。 */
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

/**
 * @brief 启动仲裁检测窗口并广播本机数据。
 * @param cb 检测窗口结束后的仲裁结果回调。
 * @return 成功返回 0，失败返回 -1。
 */
int prox_wakeup_ble_start_det_window(det_result_cb_t cb)
{
    joyinside_log_debug(TAG, "start det window\n");
    /* 仲裁窗口已启动时拒绝重复启动。 */
    if (wake_params.det_timer_started)
    {
        joyinside_log_err(TAG, "Prox wakeup timer already started.\n");
        return -1;
    }

    /* 已有邻近设备时窗口要短一点，避免重复参与仲裁。 */
    uint64_t to_ms = PROX_WAKEUP_BLE_DET_WINDOW_MS; /* 本轮检测窗口，单位毫秒 */
    if (prox_wakeup_ble_dev_get_cnt() > 0)
    {
        to_ms = PROX_WAKEUP_BLE_DET_WINDOW_MS - DET_TIME_SUB_MS;
    }
    joyinside_log_debug(TAG, "det window:%u ms\n", (unsigned)to_ms);

    wake_params.cb = cb;
    /* 仲裁窗口定时器启动结果。 */
    int rc = joyinside_timer_start(wake_params.det_timer, to_ms);
    /* 定时器启动成功时记录运行状态。 */
    if (rc == 0)
    {
        wake_params.det_timer_started = true;
    }
    /* 负值减 0.5 后截断，实现对称四舍五入。 */
    else
    {
        joyinside_log_err(TAG, "Start det timer failed, rc:%d.\n", rc);
        return -1;
    }

    return send_nge_msg(to_ms);
}
