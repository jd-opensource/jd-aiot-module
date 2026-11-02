#include "iot_timer.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "joyinside_log.h"
#include "esp_heap_caps.h"

#include "app_mem.h"
#include "app_task.h"
#include "app_task_prio.h"
#include "drv_at_uart.h"
#include "svc_dev_info.h"

#include "iot_cloud.h"
#include "iot_property.h"
#include "object_model.h"

/* ============================ iot_timer 框架卡 ============================
 * 职责：维护 25 个定时器槽位，到期时通知主机并向云端上报，槽位表写入 Flash。
 *
 *   来源（入口 3）                    关键链路（本文件）                       去向（出口 4）
 * ① 云端写属性 ─► iot_timer_prop_write ─► 解析组合值 ─► device_set_timer ─┬─► 写 Flash
 *                                                                         └─► 属性变更 ─► 云
 * ② 云端读属性 ─► iot_timer_prop_read_fill ─► 锁内快照 ─► 组合值应答
 * ③ 连接建立 ─► iot_timer_notify ─► 全部槽位快照 ─► 整包属性通知 ─► 云
 *   调度任务 timer_worker ─► 扫描到期 ─┬─► timer_fire ─► AT UART 通知主机
 *                                     └─► timer_report_change ─► 属性变更 ─► 云
 *
 * [前置条件] 槽位表读写都在 s_lock 里做；触发和上报放到锁外做。
 * 时序：到期扫描（持锁消费并写 Flash）→ 锁外逐个触发 → 按最近期限阻塞等待
 * 文件职责：iot_timer.c 定时器槽位、调度与上报 | iot_alarm.c 闹钟槽位与触发
 * ========================================================================= */

/* 定时器触发时通过 AT 控制面通知主机。 */
#define IOT_TIMER_SWITCH_CMD          0x0109

/* 槽位表容量：24 个普通定时器槽位 + 1 个倒计时槽位。 */
#define IOT_TIMER_MAX                 (XIOT_PIID_TIMER_MAX - XIOT_PIID_TIMER_1 + 1)
#define IOT_TIMER_COUNTDOWN_SLOT      (IOT_TIMER_MAX - 1)

/* 设备标识和云端消息包标识的缓冲区长度，单位字节。 */
#define IOT_DID_MAX                   64
#define IOT_PACKET_ID_MAX             21

/* 有定时器待触发时定期复查墙上时间，用来感知系统时间被校准；无定时器时无限阻塞。 */
#define IOT_TIMER_RECHECK_MS          2000

/* 一秒的毫秒数，用于把秒差换成等待毫秒。 */
#define IOT_MS_PER_SEC                1000U

typedef struct
{
    uint32_t timestamp_sec;           /* 计划触发的 Unix 时间戳秒。 */
    uint32_t countdown_sec;           /* 倒计时配置秒数。 */
    uint32_t timer_id;                /* 槽位索引，为保持 Flash 布局及日志兼容而保留。 */
    uint32_t piid;                    /* 定时器属性标识。 */
    bool     on_off;                  /* 触发时通知主机的开关值。 */
    bool     valid;                   /* 槽位是否启用。 */
    bool     is_countdown;            /* 是否为倒计时槽位。 */
} iot_timer_prop_t;

/* 云端下发的定时器组合值，解析后只有这四个字段有用。 */
typedef struct
{
    uint32_t timestamp_sec;           /* 触发时间戳秒。 */
    uint32_t countdown_sec;           /* 倒计时秒数。 */
    bool     on_off;                  /* 触发时通知的开关值。 */
    bool     valid;                   /* 槽位是否启用。 */
} iot_timer_cmd_t;

/* 定时器调度任务。 */
static void timer_worker(void *arg);

/* 调度任务的创建参数。 */
static const app_task_spec_t s_worker_spec =
{
    .name        = "iot_timer",
    .fn          = timer_worker,
    .stack_bytes = APP_TASK_STACK_TIMER_SCHED,
    .priority    = APP_TASK_PRIO_TIMER_SCHED,
    .core_id     = APP_TASK_CORE_ANY,
    .caps        = MALLOC_CAP_SPIRAM, /* 使用 PSRAM 栈 */
};

/* 日志标签。 */
static const char *TAG = "iot_timer";

/* 需要写入 Flash 的定时器槽位表。 */
static iot_timer_prop_t  s_timers[IOT_TIMER_MAX];
/* 工作任务的到期列表暂存区；只有调度任务用，无需加锁。 */
static iot_timer_prop_t  s_due[IOT_TIMER_MAX];
/* 保护定时器表读写与 Flash 写入操作。 */
static SemaphoreHandle_t s_lock;
/* 调度任务句柄，用于唤醒它按新配置重算最近期限。 */
static TaskHandle_t      s_worker;
/* 记录子系统是否已经启动。 */
static bool              s_started;

/**
 * @brief 映射属性标识到槽位。
 * @param[in] piid 定时器属性标识。
 * @return 有效槽位索引；不支持时返回 -1。
 */
static int slot_for_piid(uint32_t piid)
{
    /* 倒计时属性固定映射到最后一个专用槽位。 */
    if (piid == XIOT_PIID_COUNTDOWN_TIMER)
    {
        return IOT_TIMER_COUNTDOWN_SLOT;
    }

    /* 普通定时器属性按相对 XIOT_PIID_TIMER_1 的偏移映射槽位。 */
    if (piid >= XIOT_PIID_TIMER_1 && piid < XIOT_PIID_TIMER_MAX)
    {
        return (int)(piid - XIOT_PIID_TIMER_1);
    }
    return -1;
}

/* 把属性读取结果标记为失败，并写清失败原因。 */
static void timer_read_fail(xiot_prop_result_t *out, const char *reason)
{
    out->status = -1;
    out->description = reason;
    out->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
}

/* 字段类型是 INT32 时取它的值，其他类型忽略。 */
static void timer_take_uint32(const xiot_prop_val_t *pval, uint32_t *out)
{
    if (pval->type == XIOT_PROPERTY_TYPE_INT32)
    {
        *out = (uint32_t)pval->i;
    }
}

/* 字段类型是布尔值时取它的值，其他类型忽略。 */
static void timer_take_bool(const xiot_prop_val_t *pval, bool *out)
{
    if (pval->type == XIOT_PROPERTY_TYPE_BOOL)
    {
        *out = pval->u ? true : false;
    }
}

/* 有客户端且链路已连接时才允许发云端消息。 */
static bool timer_is_report_ready(void *client)
{
    return client && iot_cloud_is_connected();
}

/**
 * @brief 持锁将完整定时器表写入 Flash。
 * @return 无。
 */
static void write_flash_locked(void)
{
    /* 写入 Flash 失败时记录错误，内存里的槽位状态继续使用。 */
    if (dev_info_set(KV_TIMER_CONFIG, s_timers, sizeof(s_timers)) != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to write timer table to Flash");
    }
}

/**
 * @brief 从 Flash 读取定时器表。
 * @return 无。
 */
static void load_from_kv(void)
{
    /* 读取失败时清空全部槽位，按全禁用的默认状态运行。 */
    if (dev_info_get(KV_TIMER_CONFIG, (char *)s_timers, sizeof(s_timers)) != ESP_OK)
    {
        memset(s_timers, 0, sizeof(s_timers));
        joyinside_log_info(TAG, "No stored timers");
    }
}

/* 分配组合属性容器及其两个数组，任一失败都释放全部内存并返回 NULL。 */
static xiot_props_t *timer_combination_alloc(int n)
{
    xiot_props_t *props = app_mem_calloc_psram(1, sizeof(xiot_props_t)); /* 组合属性容器。 */

    if (!props)
    {
        joyinside_log_err(TAG, "OOM building timer combination");
        return NULL;
    }
    props->infos = app_mem_calloc_psram(n, sizeof(xiot_prop_info_t));
    props->vals  = app_mem_calloc_psram(n, sizeof(xiot_prop_val_t));

    if (!props->infos || !props->vals)
    {
        joyinside_log_err(TAG, "OOM building timer combination");
        app_mem_free(props->infos);
        app_mem_free(props->vals);
        app_mem_free(props);
        return NULL;
    }
    props->prop_cnt = n;
    return props;
}

/* 填时间、开关、有效位三个固定字段。 */
static void timer_combination_fill_common(xiot_props_t *props, const iot_timer_prop_t *tp)
{
    props->infos[TIMER_COMBINATION_TIME].piid = XIOT_PIID_TIME;
    props->vals[TIMER_COMBINATION_TIME].type  = XIOT_PROPERTY_TYPE_UINT32;
    props->vals[TIMER_COMBINATION_TIME].u     = tp->timestamp_sec;

    props->infos[TIMER_COMBINATION_SWITCH].piid = XIOT_PIID_SWITCH;
    props->vals[TIMER_COMBINATION_SWITCH].type  = XIOT_PROPERTY_TYPE_BOOL;
    props->vals[TIMER_COMBINATION_SWITCH].u     = tp->on_off ? 1 : 0;

    props->infos[TIMER_COMBINATION_VAL].piid = XIOT_PIID_VAL;
    props->vals[TIMER_COMBINATION_VAL].type  = XIOT_PROPERTY_TYPE_BOOL;
    props->vals[TIMER_COMBINATION_VAL].u     = tp->valid ? 1 : 0;
}

/* 倒计时槽位额外填倒计时秒数。 */
static void timer_combination_fill_countdown(xiot_props_t *props, const iot_timer_prop_t *tp)
{
    props->infos[TIMER_COMBINATION_COUNTDOWN].piid = XIOT_PIID_COUNTDOWN;
    props->vals[TIMER_COMBINATION_COUNTDOWN].type  = XIOT_PROPERTY_TYPE_UINT32;
    props->vals[TIMER_COMBINATION_COUNTDOWN].u     = tp->countdown_sec;
}

/**
 * @brief 构造定时器组合属性。
 * @param[in] tp 定时器槽位快照。
 * @param[out] out_val 接收组合属性及其动态内存。
 * @return 成功返回 ESP_OK；内存不足返回 ESP_ERR_NO_MEM。
 */
static esp_err_t build_timer_combination(const iot_timer_prop_t *tp, xiot_prop_val_t *out_val)
{
    int n = tp->is_countdown ? COUNTDOWN_COMBINATION_NUM : TIMER_COMBINATION_NUM; /* 字段数量。 */

    /* 第 1 步：分配组合属性容器。 */
    xiot_props_t *props = timer_combination_alloc(n);
    if (!props)
    {
        return ESP_ERR_NO_MEM;
    }

    /* 第 2 步：填固定三字段；倒计时槽位再补一个倒计时字段。 */
    timer_combination_fill_common(props, tp);
    if (tp->is_countdown)
    {
        timer_combination_fill_countdown(props, tp);
    }

    /* 收尾：组合值交给调用方，内存由 iot_timer_combination_release 释放。 */
    out_val->type = XIOT_PROPERTY_TYPE_COMBINATION;
    out_val->p    = props;
    return ESP_OK;
}

/* 锁内复制全部定时器槽位到快照。 */
static void timer_snapshot_all(iot_timer_prop_t *snap)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(snap, s_timers, sizeof(s_timers));
    xSemaphoreGive(s_lock);
}

/* 分配定时器通知用的属性元信息和组合值数组；失败时释放已分配的并返回 false。 */
static bool timer_notify_alloc(xiot_prop_info_t **infos, xiot_prop_val_t **vals)
{
    *infos = app_mem_calloc_psram(IOT_TIMER_MAX, sizeof(xiot_prop_info_t));
    *vals  = app_mem_calloc_psram(IOT_TIMER_MAX, sizeof(xiot_prop_val_t));

    if (!*infos || !*vals)
    {
        joyinside_log_err(TAG, "OOM in timer notify");
        app_mem_free(*infos);
        app_mem_free(*vals);
        return false;
    }
    return true;
}

/* 把一条定时器属性变更发给云端；读不到 DID 或消息构造失败就不发。 */
static void timer_report_property_change(void *client, uint32_t piid, const xiot_prop_val_t *val)
{
    char did[IOT_DID_MAX] = { 0 }; /* 设备标识缓冲区。 */

    /* 前置条件：读不到 DID 就无法生成有效上报。 */
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK)
    {
        return;
    }

    /* 第 1 步：填待上报属性的标识信息。 */
    xiot_prop_info_t info = { 0 };
    info.did  = did;
    info.siid = XIOT_SRV_TIMER;
    info.piid = piid;

    /* 第 2 步：取包标识、构造属性变更消息，构造成功就发送并释放。 */
    char ids[IOT_PACKET_ID_MAX] = { 0 }; /* 云端消息包标识缓冲区。 */
    xcp_client_get_packet_id(client, ids);
    cJSON *report = xiot_property_change_message_create(ids, &info, (xiot_prop_val_t *)val, 1);
    if (report)
    {
        xcp_client_send(client, report);
        cJSON_Delete(report);
    }
}

/**
 * @brief 上报单个定时器的最新状态。
 * @param[in] snap 待上报的定时器快照。
 * @return 无。
 */
static void timer_report_change(const iot_timer_prop_t *snap)
{
    void *client = iot_cloud_get_client(); /* 当前云端客户端句柄。 */
    xiot_prop_val_t val = { 0 };           /* 待上报的组合属性值。 */

    /* 前置条件：客户端不存在或云链路未连接时不执行上报。 */
    if (!timer_is_report_ready(client))
    {
        return;
    }

    /* 第 1 步：构造组合属性，构造失败就终止本次上报。 */
    if (build_timer_combination(snap, &val) != ESP_OK)
    {
        return;
    }

    /* 第 2 步：发属性变更消息，最后释放组合属性。 */
    timer_report_property_change(client, snap->piid, &val);
    iot_timer_combination_release(&val);
}

/**
 * @brief 通知主机定时器到期并同步云端。
 * @param[in] snap 已消费的定时器快照。
 * @return 无。
 */
static void timer_fire(const iot_timer_prop_t *snap)
{
    /* 到期先打一条日志，方便和主机侧记录对齐。 */
    joyinside_log_warn(TAG, "========== TIMER FIRED: piid=%u switch=%s ==========",
                       (unsigned)snap->piid, snap->on_off ? "ON" : "OFF");

    /* 第 1 步：把开关值单字节异步发给主机，XMODEM 传输期间由底层抑制。 */
    uint8_t payload = snap->on_off ? 1 : 0; /* 通知主机的开关值。 */
    drv_at_uart_raw_send(IOT_TIMER_SWITCH_CMD, &payload, 1);

    /* 第 2 步：向云端上报已清除的定时器状态。 */
    timer_report_change(snap);
}

/* 持锁扫描槽位：到期的取出并置为失效，同时算出最近一个未到期的期限。 */
static int timer_scan_due(uint32_t now, uint32_t *next)
{
    int due_cnt = 0; /* 本轮到期槽位数量。 */

    *next = UINT32_MAX;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < IOT_TIMER_MAX; i++)
    {
        /* 槽位未启用时跳过。 */
        if (!s_timers[i].valid)
        {
            continue;
        }

        /* 触发时间不晚于当前时间：先置失效保证只触发一次，再放进到期列表。 */
        if (s_timers[i].timestamp_sec <= now)
        {
            s_timers[i].valid = false;
            s_due[due_cnt++] = s_timers[i];
        }
        /* 还没到期且早于当前候选期限：更新最近期限。 */
        else if (s_timers[i].timestamp_sec < *next)
        {
            *next = s_timers[i].timestamp_sec;
        }
    }

    /* 有槽位被消费时把失效状态写回 Flash。 */
    if (due_cnt > 0)
    {
        write_flash_locked();
    }
    xSemaphoreGive(s_lock);
    return due_cnt;
}

/* 锁外逐个触发本轮到期的槽位。 */
static void timer_fire_due(int due_cnt)
{
    for (int i = 0; i < due_cnt; i++)
    {
        timer_fire(&s_due[i]);
    }
}

/* 按最近期限算本次阻塞的 tick 数；没有待触发定时器时无限等待。 */
static TickType_t timer_wait_ticks(uint32_t next, uint32_t now)
{
    /* 没有待触发定时器时一直等到有通知。 */
    if (next == UINT32_MAX)
    {
        return portMAX_DELAY;
    }

    /* 最近期限与当前时间的秒差，限制在复查窗口内以感知系统时间校准。 */
    uint32_t delta_sec = (next > now) ? (next - now) : 0U;
    uint32_t delta_ms = (delta_sec >= IOT_TIMER_RECHECK_MS / IOT_MS_PER_SEC)
                            ? IOT_TIMER_RECHECK_MS
                            : delta_sec * IOT_MS_PER_SEC;
    return pdMS_TO_TICKS(delta_ms);
}

/**
 * @brief 设置一个定时器槽位并写入 Flash。
 * @param[in] piid 定时器属性标识。
 * @param[in] timestamp 触发时间戳秒。
 * @param[in] countdown_sec 倒计时秒数。
 * @param[in] on_off 触发时通知的开关值。
 * @param[in] valid 是否启用槽位。
 * @return 成功返回 0；失败返回 -1。
 */
int device_set_timer(uint32_t piid, uint32_t timestamp, uint32_t countdown_sec, bool on_off, bool valid)
{
    /* 前置条件：子系统已启动，否则无法写槽位表。 */
    if (!s_lock)
    {
        joyinside_log_err(TAG, "Set timer: subsystem not started");
        return -1;
    }

    /* 前置条件：属性标识要能映射到槽位。 */
    int slot = slot_for_piid(piid); /* 属性标识对应的槽位索引。 */
    if (slot < 0)
    {
        joyinside_log_warn(TAG, "Set timer rejected: invalid piid %u", (unsigned)piid);
        return -1;
    }

    /* 第 1 步：持锁更新槽位并写 Flash。 */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_timers[slot].is_countdown  = (piid == XIOT_PIID_COUNTDOWN_TIMER);
    s_timers[slot].timestamp_sec = timestamp;
    s_timers[slot].countdown_sec = countdown_sec;
    s_timers[slot].on_off        = on_off;
    s_timers[slot].valid         = valid;
    s_timers[slot].piid          = piid;
    s_timers[slot].timer_id      = (uint32_t)slot;
    write_flash_locked();
    xSemaphoreGive(s_lock);

    /* 第 2 步：打日志并唤醒调度任务按新配置重算最近期限。 */
    joyinside_log_info(TAG, "Set timer slot=%d piid=%u ts=%u valid=%d", slot, (unsigned)piid,
                       (unsigned)timestamp, (int)valid);
    if (s_worker)
    {
        xTaskNotifyGive(s_worker);
    }
    return 0;
}

/* 把云端下发的组合属性拆成时间、倒计时、开关和有效位。 */
static void timer_parse_combination(const xiot_props_t *props, iot_timer_cmd_t *cmd)
{
    /* 云端按协议以 INT32 下发时间和倒计时。 */
    for (int i = 0; i < props->prop_cnt; i++)
    {
        const xiot_prop_info_t *pinfo = props->infos + i; /* 当前字段的属性元信息。 */
        const xiot_prop_val_t *pval = props->vals + i;    /* 当前字段的属性值。 */

        switch (pinfo->piid)
        {
        case XIOT_PIID_TIME:
            timer_take_uint32(pval, &cmd->timestamp_sec);
            break;
        case XIOT_PIID_SWITCH:
            timer_take_bool(pval, &cmd->on_off);
            break;
        case XIOT_PIID_VAL:
            timer_take_bool(pval, &cmd->valid);
            break;
        case XIOT_PIID_COUNTDOWN:
            timer_take_uint32(pval, &cmd->countdown_sec);
            break;
        default:
            break;
        }
    }
}

/**
 * @brief 填充指定定时器的属性读取结果。
 * @param[in] piid 定时器属性标识。
 * @param[out] out 属性读取结果。
 * @return 无。
 */
void iot_timer_prop_read_fill(uint32_t piid, xiot_prop_result_t *out)
{
    /* 前置条件：输出指针为空时无法填充结果。 */
    if (!out)
    {
        return;
    }

    /* 前置条件：子系统未启动时只能报不可用。 */
    if (!s_lock)
    {
        timer_read_fail(out, "timer unavailable");
        return;
    }

    /* 前置条件：属性标识要能映射到槽位。 */
    int slot = slot_for_piid(piid); /* 属性标识对应的槽位索引。 */
    if (slot < 0)
    {
        timer_read_fail(out, "timer get failed");
        return;
    }

    /* 第 1 步：锁内复制该槽位快照。 */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    iot_timer_prop_t snap = s_timers[slot]; /* 锁内复制的单个槽位快照。 */
    xSemaphoreGive(s_lock);

    /* 第 2 步：用快照构造组合属性，失败时标记读取失败。 */
    if (build_timer_combination(&snap, &out->val) != ESP_OK)
    {
        timer_read_fail(out, "timer get failed");
    }
}

/**
 * @brief 解析并保存云端下发的定时器组合属性。
 * @param[in] piid 定时器属性标识。
 * @param[in] val 待解析的组合属性。
 * @param[out] result 属性写入结果。
 * @return 无。
 */
void iot_timer_prop_write(uint32_t piid, const xiot_prop_val_t *val, xiot_prop_result_t *result)
{
    iot_timer_cmd_t cmd = { 0 }; /* 从组合值里解析出来的定时器配置。 */

    /* 前置条件：输入值和结果指针都要有效。 */
    if (!val || !result)
    {
        return;
    }

    /* 前置条件：只接受组合属性，其他类型标记类型错误。 */
    if (val->type != XIOT_PROPERTY_TYPE_COMBINATION || !val->p)
    {
        result->status = -1;
        result->description = "property type error";
        return;
    }

    /* 第 1 步：解析组合字段并落盘，piid 无效时标记为不支持。 */
    timer_parse_combination(val->p, &cmd);
    joyinside_log_info(TAG, "Write timer piid=%u ts=%u on_off=%d valid=%d cd=%u",
                       (unsigned)piid, (unsigned)cmd.timestamp_sec, (int)cmd.on_off,
                       (int)cmd.valid, (unsigned)cmd.countdown_sec);
    if (device_set_timer(piid, cmd.timestamp_sec, cmd.countdown_sec, cmd.on_off, cmd.valid) != 0)
    {
        result->status = -1;
        result->description = "timer piid not support";
        return;
    }

    /* 第 2 步：链路可用时把请求里的组合值原样回报云端，不重读槽位。 */
    void *client = iot_cloud_get_client(); /* 当前云端客户端句柄。 */
    if (!timer_is_report_ready(client))
    {
        return;
    }
    timer_report_property_change(client, piid, val);
}

/**
 * @brief 释放本模块创建的组合属性。
 * @param[in,out] val 待释放的组合属性。
 * @return 无。
 */
void iot_timer_combination_release(xiot_prop_val_t *val)
{
    /* 输入为空、类型非组合属性或容器为空时无需释放。 */
    if (!val || val->type != XIOT_PROPERTY_TYPE_COMBINATION || !val->p)
    {
        return;
    }
    app_mem_free(val->p->infos);
    app_mem_free(val->p->vals);
    app_mem_free(val->p);
    val->p = NULL;
}

/* 填 25 条槽位属性：前 24 条是普通定时器，最后一条是倒计时槽位。 */
static void timer_notify_fill(xiot_prop_info_t *infos, xiot_prop_val_t *vals,
                              const iot_timer_prop_t *snap, const char *did)
{
    for (int i = 0; i < IOT_TIMER_MAX; i++)
    {
        uint32_t piid = XIOT_PIID_TIMER_1 + i; /* 当前槽位对应的属性标识。 */
        infos[i].did  = did;
        infos[i].siid = XIOT_SRV_TIMER;
        infos[i].piid = (piid == XIOT_PIID_TIMER_MAX) ? XIOT_PIID_COUNTDOWN_TIMER : piid;
        build_timer_combination(&snap[i], &vals[i]);
    }
}

/* 释放通知数组里每个组合属性以及两个数组本身。 */
static void timer_notify_release(xiot_prop_info_t *infos, xiot_prop_val_t *vals)
{
    for (int i = 0; i < IOT_TIMER_MAX; i++)
    {
        iot_timer_combination_release(&vals[i]);
    }
    app_mem_free(infos);
    app_mem_free(vals);
}

/**
 * @brief 通知指定客户端全部定时器槽位。
 * @param[in] client 云端客户端句柄。
 * @return 无。
 */
void iot_timer_notify(void *client)
{
    xiot_prop_info_t *infos = NULL;        /* 通知用的属性元信息数组。 */
    xiot_prop_val_t  *vals  = NULL;        /* 通知用的组合属性数组。 */
    iot_timer_prop_t  snap[IOT_TIMER_MAX]; /* 全部槽位的锁内快照。 */
    char did[IOT_DID_MAX] = { 0 };         /* 设备标识缓冲区。 */

    /* 前置条件：客户端为空或子系统未初始化时无法通知。 */
    if (!client || !s_lock)
    {
        return;
    }

    /* 第 1 步：锁内复制全部槽位，再取设备标识。 */
    timer_snapshot_all(snap);
    dev_info_get(KV_DEV_DID, did, sizeof(did));

    /* 第 2 步：分配并填充通知数组，分配失败就整体放弃。 */
    if (!timer_notify_alloc(&infos, &vals))
    {
        return;
    }
    timer_notify_fill(infos, vals, snap, did);

    /* 第 3 步：整包发出后释放组合属性和两个数组。 */
    (void)iot_property_notify_batch(client, infos, vals, IOT_TIMER_MAX);
    timer_notify_release(infos, vals);
}

/**
 * @brief 扫描、消费并触发到期定时器。
 * @param[in] arg 任务参数，本实现未使用。
 * @return 无。
 */
static void timer_worker(void *arg)
{
    (void)arg;
    joyinside_log_info(TAG, "Timer worker started");

    for (;;)
    {
        time_t now = 0; /* 本轮扫描使用的当前时间。 */
        time(&now);

        /* 第 1 步：持锁消费到期槽位，顺便算出最近一个未到期期限。 */
        uint32_t next = 0; /* 最近一个未到期定时器的期限秒。 */
        int due_cnt = timer_scan_due((uint32_t)now, &next);

        /* 第 2 步：锁外逐个触发。 */
        timer_fire_due(due_cnt);

        /* 第 3 步：按最近期限阻塞等通知；有新的设置或保存会立刻唤醒。 */
        ulTaskNotifyTake(pdTRUE, timer_wait_ticks(next, (uint32_t)now));
    }
}

/**
 * @brief 初始化定时器存储、锁和调度任务。
 * @return 成功返回 ESP_OK；重复初始化或资源不足时返回对应错误。
 */
esp_err_t iot_timer_init(void)
{
    /* 前置条件：子系统已启动时拒绝重复初始化。 */
    if (s_started)
    {
        return ESP_ERR_INVALID_STATE;
    }

    /* 第 1 步：创建保护槽位表的互斥锁。 */
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock)
    {
        joyinside_log_err(TAG, "Failed to create timer mutex");
        return ESP_ERR_NO_MEM;
    }

    /* 第 2 步：从 Flash 恢复槽位表。 */
    load_from_kv();

    /* 第 3 步：创建调度任务；建不起来就释放互斥锁。 */
    if (app_task_create(&s_worker_spec, NULL, &s_worker) != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to create timer worker");
        vSemaphoreDelete(s_lock);
        s_lock = NULL;
        return ESP_ERR_NO_MEM;
    }

    /* 收尾：标记已启动并打印槽位数量。 */
    s_started = true;
    joyinside_log_info(TAG, "Device timer ready (%d slots)", IOT_TIMER_MAX);
    return ESP_OK;
}
