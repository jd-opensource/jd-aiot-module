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
#include "object_model.h"

/* 日志标签。 */
static const char *TAG = "iot_timer";

/* 定时器触发时通过 AT 控制面通知主机。 */
#define IOT_TIMER_SWITCH_CMD        0x0109

#define IOT_TIMER_MAX               (XIOT_PIID_TIMER_MAX - XIOT_PIID_TIMER_1 + 1)   /* 25 个槽位：0..23 加倒计时槽位 24 */
#define IOT_TIMER_COUNTDOWN_SLOT    (IOT_TIMER_MAX - 1)
#define IOT_DID_MAX                 64

/* 闹钟启用时定期复查墙上时间，以感知时间校准；无闹钟时无限阻塞。 */
#define IOT_TIMER_RECHECK_MS        2000

typedef struct
{
    uint32_t timestamp_sec; /* 计划触发的 Unix 时间戳秒。 */
    uint32_t countdown_sec; /* 倒计时配置秒数。 */
    uint32_t timer_id;      /* 槽位索引，为保持 KV 布局及日志兼容而保留。 */
    uint32_t piid;          /* 定时器属性标识。 */
    bool     on_off;        /* 触发时通知主机的开关值。 */
    bool     valid;         /* 槽位是否启用。 */
    bool     is_countdown;  /* 是否为倒计时槽位。 */
} iot_timer_prop_t;

/* 持久化定时器槽位表。 */
static iot_timer_prop_t  s_timers[IOT_TIMER_MAX];
/* 工作任务的到期列表暂存区；单任务使用，无需加锁。 */
static iot_timer_prop_t  s_due[IOT_TIMER_MAX];
/* 保护定时器表读写与持久化。 */
static SemaphoreHandle_t s_lock;
/* 调度任务句柄，用于唤醒重算期限。 */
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
    /* 将定时器属性映射到存储槽位。 */
    /* 倒计时属性固定映射到专用槽位。 */
    if (piid == XIOT_PIID_COUNTDOWN_TIMER)
    {
        return IOT_TIMER_COUNTDOWN_SLOT;
    }
    /* 属性达到普通定时器起点，且低于其上界时映射普通槽位。 */
    if (piid >= XIOT_PIID_TIMER_1 && piid < XIOT_PIID_TIMER_MAX)
    {
        return (int)(piid - XIOT_PIID_TIMER_1);
    }
    return -1;
}

/**
 * @brief 持锁保存完整定时器表。
 * @return 无。
 */
static void persist_locked(void)
{
    /* 持锁保存完整定时器表。 */
    /* 持久化失败时记录错误并保留内存状态。 */
    if (dev_info_set(KV_TIMER_CONFIG, s_timers, sizeof(s_timers)) != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to persist timer table");
    }
}

/**
 * @brief 从持久化存储恢复定时器表。
 * @return 无。
 */
static void load_from_kv(void)
{
    /* 从持久化存储恢复定时器表。 */
    /* 读取失败时清空全部槽位并使用默认状态。 */
    if (dev_info_get(KV_TIMER_CONFIG, (char *)s_timers, sizeof(s_timers)) != ESP_OK)
    {
        memset(s_timers, 0, sizeof(s_timers));
        joyinside_log_info(TAG, "No stored timers");
    }
}

/* --- 组合值构造与释放 ------------------------------------------------------- */

/**
 * @brief 构造定时器组合属性。
 * @param[in] tp 定时器槽位快照。
 * @param[out] out_val 接收组合属性及其动态内存。
 * @return 成功返回 ESP_OK；内存不足返回 ESP_ERR_NO_MEM。
 */
static esp_err_t build_timer_combination(const iot_timer_prop_t *tp, xiot_prop_val_t *out_val)
{
    /* 分配组合属性容器。 */
    /* 组合属性字段数量。 */
    int n = tp->is_countdown ? COUNTDOWN_COMBINATION_NUM : TIMER_COMBINATION_NUM;

    /* 动态分配的组合属性容器。 */
    xiot_props_t *props = app_mem_calloc_psram(1, sizeof(xiot_props_t));
    /* 组合属性容器分配失败时返回内存错误。 */
    if (!props)
    {
        joyinside_log_err(TAG, "OOM building timer combination");
        return ESP_ERR_NO_MEM;
    }
    props->infos = app_mem_calloc_psram(n, sizeof(xiot_prop_info_t));
    props->vals  = app_mem_calloc_psram(n, sizeof(xiot_prop_val_t));
    /* 元信息数组或值数组任一分配失败时释放全部内存。 */
    if (!props->infos || !props->vals)
    {
        joyinside_log_err(TAG, "OOM building timer combination");
        app_mem_free(props->infos);
        app_mem_free(props->vals);
        app_mem_free(props);
        return ESP_ERR_NO_MEM;
    }
    props->prop_cnt = n;

    /* 填充时间、开关、有效位及可选倒计时。 */
    props->infos[TIMER_COMBINATION_TIME].piid = XIOT_PIID_TIME;
    props->vals[TIMER_COMBINATION_TIME].type  = XIOT_PROPERTY_TYPE_UINT32;
    props->vals[TIMER_COMBINATION_TIME].u     = tp->timestamp_sec;

    props->infos[TIMER_COMBINATION_SWITCH].piid = XIOT_PIID_SWITCH;
    props->vals[TIMER_COMBINATION_SWITCH].type  = XIOT_PROPERTY_TYPE_BOOL;
    props->vals[TIMER_COMBINATION_SWITCH].u     = tp->on_off ? 1 : 0;

    props->infos[TIMER_COMBINATION_VAL].piid = XIOT_PIID_VAL;
    props->vals[TIMER_COMBINATION_VAL].type  = XIOT_PROPERTY_TYPE_BOOL;
    props->vals[TIMER_COMBINATION_VAL].u     = tp->valid ? 1 : 0;

    /* 倒计时槽位需附带倒计时秒数字段。 */
    if (tp->is_countdown)
    {
        props->infos[TIMER_COMBINATION_COUNTDOWN].piid = XIOT_PIID_COUNTDOWN;
        props->vals[TIMER_COMBINATION_COUNTDOWN].type  = XIOT_PROPERTY_TYPE_UINT32;
        props->vals[TIMER_COMBINATION_COUNTDOWN].u     = tp->countdown_sec;
    }

    out_val->type = XIOT_PROPERTY_TYPE_COMBINATION;
    out_val->p    = props;
    return ESP_OK;
}

/**
 * @brief 释放本模块创建的组合属性。
 * @param[in,out] val 待释放的组合属性。
 * @return 无。
 */
void iot_timer_combination_release(xiot_prop_val_t *val)
{
    /* 校验并释放组合属性内存。 */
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

/* --- 触发流程（工作任务，不持锁） ------------------------------------------ */

/**
 * @brief 上报单个定时器的最新状态。
 * @param[in] snap 待上报的定时器快照。
 * @return 无。
 */
static void timer_report_change(const iot_timer_prop_t *snap)
{
    /* 校验云链路并读取设备标识。 */
    /* 当前云端客户端句柄。 */
    void *client = iot_cloud_get_client();
    /* 客户端不存在或云链路未连接时不执行上报。 */
    if (!client || !iot_cloud_is_connected())
    {
        return;
    }

    /* 设备标识缓冲区。 */
    char did[IOT_DID_MAX] =
    {
        0
    };
    /* 设备标识读取失败时无法生成有效上报。 */
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK)
    {
        return;
    }

    /* 构造并上报定时器组合属性。 */
    /* 待上报的组合属性值。 */
    xiot_prop_val_t val =
    {
        0
    };
    /* 组合属性构造失败时终止本次上报。 */
    if (build_timer_combination(snap, &val) != ESP_OK)
    {
        return;
    }

    /* 待上报属性的标识信息。 */
    xiot_prop_info_t info =
    {
        0
    };
    info.did  = did;
    info.siid = XIOT_SRV_TIMER;
    info.piid = snap->piid;

    /* 云端消息包标识缓冲区。 */
    char ids[21] =
    {
        0
    };
    xcp_client_get_packet_id(client, ids);
    /* 属性变更消息对象。 */
    cJSON *report = xiot_property_change_message_create(ids, &info, &val, 1);
    /* 消息创建成功时发送并释放 JSON 对象。 */
    if (report)
    {
        xcp_client_send(client, report);
        cJSON_Delete(report);
    }
    iot_timer_combination_release(&val);
}

/**
 * @brief 通知主机定时器到期并同步云端。
 * @param[in] snap 已消费的定时器快照。
 * @return 无。
 */
static void timer_fire(const iot_timer_prop_t *snap)
{
    /* 记录定时器到期状态。 */
    joyinside_log_warn(TAG, "========== TIMER FIRED: piid=%u switch=%s ==========",
                       (unsigned)snap->piid, snap->on_off ? "ON" : "OFF");
    /* 异步通知主机，XMODEM 传输期间由底层抑制。 */
    /* 通知主机的单字节开关值。 */
    uint8_t payload = snap->on_off ? 1 : 0;
    drv_at_uart_raw_send(IOT_TIMER_SWITCH_CMD, &payload, 1);

    /* 向云端上报已清除的闹钟状态。 */
    timer_report_change(snap);
}

/**
 * @brief 扫描、消费并触发到期定时器。
 * @param[in] arg 任务参数，本实现未使用。
 * @return 无。
 */
static void timer_worker(void *arg)
{
    /* 循环扫描并消费到期定时器。 */
    (void)arg;
    joyinside_log_info(TAG, "Timer worker started");

    while (1)
    {
        /* 本轮扫描使用的当前时间。 */
        time_t now = 0;
        time(&now);

        /* 本轮到期定时器暂存区。 */
        iot_timer_prop_t *due = s_due;
        /* 本轮到期定时器数量。 */
        int due_cnt = 0;
        /* 尚未到期定时器的最近期限。 */
        uint32_t next = UINT32_MAX;

        xSemaphoreTake(s_lock, portMAX_DELAY);
        /* i 遍历当前处理范围内的元素。 */
        for (int i = 0; i < IOT_TIMER_MAX; i++)
        {
            /* 槽位未启用时跳过本轮处理。 */
            if (!s_timers[i].valid)
            {
                continue;
            }
            /* 触发时间不晚于当前时间时消费该槽位。 */
            if (s_timers[i].timestamp_sec <= (uint32_t)now)
            {
                s_timers[i].valid = false;      /* 触发前消费，确保仅执行一次 */
                due[due_cnt++] = s_timers[i];
            }
            /* 未到期且早于当前候选期限时更新最近期限。 */
            else if (s_timers[i].timestamp_sec < next)
            {
                next = s_timers[i].timestamp_sec;
            }
        }
        /* 存在已消费槽位时持久化失效状态。 */
        if (due_cnt > 0)
        {
            persist_locked();
        }
        xSemaphoreGive(s_lock);

        /* 锁外触发到期任务。 */
        /* i 遍历当前处理范围内的元素。 */
        for (int i = 0; i < due_cnt; i++)
        {
            timer_fire(&due[i]);
        }

        /* 按最近期限计算下一次唤醒。 */
        /* 任务下一次阻塞等待的 tick 数。 */
        TickType_t wait;
        /* 没有待触发定时器时无限等待通知。 */
        if (next == UINT32_MAX)
        {
            wait = portMAX_DELAY;
        }
        /* 存在待触发定时器时按最近期限有限等待。 */
        else
        {
            /* 限制休眠窗口，以感知系统时间调整。 */
            /* 最近期限与当前时间的非负秒差。 */
            uint32_t delta_sec = (next > (uint32_t)now) ? (next - (uint32_t)now) : 0U;
            /* 限制在复查窗口内的等待毫秒数。 */
            uint32_t delta_ms = (delta_sec >= IOT_TIMER_RECHECK_MS / 1000U)
                                    ? IOT_TIMER_RECHECK_MS
                                    : delta_sec * 1000U;
            wait = pdMS_TO_TICKS(delta_ms);
        }
        ulTaskNotifyTake(pdTRUE, wait);
    }
}

/* --- 公共接口：设置、读取、写入与通知 ------------------------------------- */

/**
 * @brief 初始化定时器存储、锁和调度任务。
 * @return 成功返回 ESP_OK；重复初始化或资源不足时返回对应错误。
 */
esp_err_t iot_timer_init(void)
{
    /* 检查初始化状态并创建互斥锁。 */
    /* 子系统已启动时拒绝重复初始化。 */
    if (s_started)
    {
        return ESP_ERR_INVALID_STATE;
    }

    s_lock = xSemaphoreCreateMutex();
    /* 互斥锁不可用时无法继续操作。 */
    if (!s_lock)
    {
        joyinside_log_err(TAG, "Failed to create timer mutex");
        return ESP_ERR_NO_MEM;
    }

    /* 恢复配置并启动调度任务。 */
    load_from_kv();

    /* 调度任务创建参数。 */
    const app_task_spec_t spec =
    {
        .name        = "iot_timer",
        .fn          = timer_worker,
        .stack_bytes = APP_TASK_STACK_TIMER_SCHED,
        .priority    = APP_TASK_PRIO_TIMER_SCHED,
        .core_id     = APP_TASK_CORE_ANY,
        .caps        = MALLOC_CAP_SPIRAM,   /* 使用 PSRAM 栈 */
    };
    /* 调度任务创建失败时释放互斥锁。 */
    if (app_task_create(&spec, NULL, &s_worker) != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to create timer worker");
        vSemaphoreDelete(s_lock);
        s_lock = NULL;
        return ESP_ERR_NO_MEM;
    }

    s_started = true;
    joyinside_log_info(TAG, "Device timer ready (%d slots)", IOT_TIMER_MAX);
    return ESP_OK;
}

/**
 * @brief 设置并持久化一个定时器槽位。
 * @param[in] piid 定时器属性标识。
 * @param[in] timestamp 触发时间戳秒。
 * @param[in] countdown_sec 倒计时秒数。
 * @param[in] on_off 触发时通知的开关值。
 * @param[in] valid 是否启用槽位。
 * @return 成功返回 0；失败返回 -1。
 */
int device_set_timer(uint32_t piid, uint32_t timestamp, uint32_t countdown_sec, bool on_off, bool valid)
{
    /* 校验子系统状态与属性槽位。 */
    /* 互斥锁不可用时无法继续操作。 */
    if (!s_lock)
    {
        joyinside_log_err(TAG, "Set timer: subsystem not started");
        return -1;
    }
    /* 属性标识对应的槽位索引。 */
    int slot = slot_for_piid(piid);
    /* 属性未映射到有效槽位时拒绝操作。 */
    if (slot < 0)
    {
        joyinside_log_warn(TAG, "Set timer rejected: invalid piid %u", (unsigned)piid);
        return -1;
    }

    /* 持锁更新并保存定时器。 */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_timers[slot].is_countdown  = (piid == XIOT_PIID_COUNTDOWN_TIMER);
    s_timers[slot].timestamp_sec = timestamp;
    s_timers[slot].countdown_sec = countdown_sec;
    s_timers[slot].on_off        = on_off;
    s_timers[slot].valid         = valid;
    s_timers[slot].piid          = piid;
    s_timers[slot].timer_id      = (uint32_t)slot;
    persist_locked();
    xSemaphoreGive(s_lock);

    joyinside_log_info(TAG, "Set timer slot=%d piid=%u ts=%u valid=%d", slot, (unsigned)piid, (unsigned)timestamp, (int)valid);

    /* 唤醒任务并按新配置重算最近期限。 */
    /* 调度任务存在时通知其重算最近期限。 */
    if (s_worker)
    {
        xTaskNotifyGive(s_worker);
    }
    return 0;
}

/**
 * @brief 填充指定定时器的属性读取结果。
 * @param[in] piid 定时器属性标识。
 * @param[out] out 属性读取结果。
 * @return 无。
 */
void iot_timer_prop_read_fill(uint32_t piid, xiot_prop_result_t *out)
{
    /* 校验输出参数与定时器槽位。 */
    /* 输出指针为空时无法填充结果。 */
    if (!out)
    {
        return;
    }
    /* 互斥锁不可用时无法继续操作。 */
    if (!s_lock)
    {
        out->status = -1;
        out->description = "timer unavailable";
        out->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
        return;
    }
    /* 属性标识对应的槽位索引。 */
    int slot = slot_for_piid(piid);
    /* 属性未映射到有效槽位时拒绝操作。 */
    if (slot < 0)
    {
        out->status = -1;
        out->description = "timer get failed";
        out->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
        return;
    }

    /* 获取快照并构造组合属性。 */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    /* 锁内复制的单个槽位快照。 */
    iot_timer_prop_t snap = s_timers[slot];
    xSemaphoreGive(s_lock);

    /* 组合属性构造失败时标记读取失败。 */
    if (build_timer_combination(&snap, &out->val) != ESP_OK)
    {
        out->status = -1;
        out->description = "timer get failed";
        out->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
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
    /* 校验组合属性输入。 */
    /* 输入值或结果指针为空时无法处理写入。 */
    if (!val || !result)
    {
        return;
    }
    /* 输入类型非组合属性或容器为空时标记错误。 */
    if (val->type != XIOT_PROPERTY_TYPE_COMBINATION || !val->p)
    {
        result->status = -1;
        result->description = "property type error";
        return;
    }

    /* 解析定时器各字段并写入配置。 */
    /* 解析得到的触发时间戳秒。 */
    uint32_t timestamp = 0;
    /* 解析得到的倒计时秒数。 */
    uint32_t countdown = 0;
    /* 解析得到的触发开关值。 */
    bool on_off = false;
    /* 解析得到的槽位有效标志。 */
    bool valid = false;

    /* 输入组合属性容器。 */
    xiot_props_t *props = val->p;
    /* 云端按协议以 INT32 下发时间与倒计时。 */
    /* i 遍历当前处理范围内的元素。 */
    for (int i = 0; i < props->prop_cnt; i++)
    {
        /* 当前字段的属性元信息。 */
        xiot_prop_info_t *pinfo = props->infos + i;
        /* 当前字段的属性值。 */
        xiot_prop_val_t *pval = props->vals + i;
        switch (pinfo->piid)
        {
        case XIOT_PIID_TIME:
            /* 字段类型为 INT32 时接收其值。 */
            if (pval->type == XIOT_PROPERTY_TYPE_INT32)
            {
                timestamp = (uint32_t)pval->i;
            }
            break;
        case XIOT_PIID_SWITCH:
            /* 字段类型为布尔值时接收其值。 */
            if (pval->type == XIOT_PROPERTY_TYPE_BOOL)
            {
                on_off = pval->u ? true : false;
            }
            break;
        case XIOT_PIID_VAL:
            /* 字段类型为布尔值时接收其值。 */
            if (pval->type == XIOT_PROPERTY_TYPE_BOOL)
            {
                valid = pval->u ? true : false;
            }
            break;
        case XIOT_PIID_COUNTDOWN:
            /* 字段类型为 INT32 时接收其值。 */
            if (pval->type == XIOT_PROPERTY_TYPE_INT32)
            {
                countdown = (uint32_t)pval->i;
            }
            break;
        default:
            break;
        }
    }

    joyinside_log_info(TAG, "Write timer piid=%u ts=%u on_off=%d valid=%d cd=%u",
             (unsigned)piid, (unsigned)timestamp, (int)on_off, (int)valid, (unsigned)countdown);
    /* 定时器保存失败时返回不支持状态。 */
    if (device_set_timer(piid, timestamp, countdown, on_off, valid) != 0)
    {
        result->status = -1;
        result->description = "timer piid not support";
        return;
    }

    /* 将请求中的组合值原样回报，未重新读取槽位保存状态。 */
    /* 当前云端客户端句柄。 */
    void *client = iot_cloud_get_client();
    /* 客户端不存在或云链路未连接时不执行上报。 */
    if (!client || !iot_cloud_is_connected())
    {
        return;
    }
    /* 设备标识缓冲区。 */
    char did[IOT_DID_MAX] =
    {
        0
    };
    /* 设备标识读取失败时无法生成有效上报。 */
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK)
    {
        return;
    }
    /* 待上报属性的标识信息。 */
    xiot_prop_info_t info =
    {
        0
    };
    info.did  = did;
    info.siid = XIOT_SRV_TIMER;
    info.piid = piid;
    /* 云端消息包标识缓冲区。 */
    char ids[21] =
    {
        0
    };
    xcp_client_get_packet_id(client, ids);
    /* 属性回报消息对象。 */
    cJSON *report = xiot_property_change_message_create(ids, &info, (xiot_prop_val_t *)val, 1);
    /* 消息创建成功时发送并释放 JSON 对象。 */
    if (report)
    {
        xcp_client_send(client, report);
        cJSON_Delete(report);
    }
}

/**
 * @brief 通知指定客户端全部定时器槽位。
 * @param[in] client 云端客户端句柄。
 * @return 无。
 */
void iot_timer_notify(void *client)
{
    /* 校验客户端并获取定时器快照。 */
    /* 客户端为空或子系统未初始化时无法通知。 */
    if (!client || !s_lock)
    {
        return;
    }

    /* 锁内复制的全部槽位快照。 */
    iot_timer_prop_t snap[IOT_TIMER_MAX];
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(snap, s_timers, sizeof(snap));
    xSemaphoreGive(s_lock);

    /* 构造全部定时器属性通知。 */
    /* 通知使用的属性元信息数组。 */
    xiot_prop_info_t *infos = app_mem_calloc_psram(IOT_TIMER_MAX, sizeof(xiot_prop_info_t));
    /* 通知使用的组合属性数组。 */
    xiot_prop_val_t *vals = app_mem_calloc_psram(IOT_TIMER_MAX, sizeof(xiot_prop_val_t));
    /* 任一通知数组分配失败时释放已分配内存。 */
    if (!infos || !vals)
    {
        joyinside_log_err(TAG, "OOM in timer notify");
        app_mem_free(infos);
        app_mem_free(vals);
        return;
    }

    /* 设备标识缓冲区。 */
    char did[IOT_DID_MAX] =
    {
        0
    };
    dev_info_get(KV_DEV_DID, did, sizeof(did));

    /* i 遍历当前处理范围内的元素。 */
    for (int i = 0; i < IOT_TIMER_MAX; i++)
    {
        /* 当前槽位计算得到的属性标识。 */
        uint32_t piid = XIOT_PIID_TIMER_1 + i;
        infos[i].did  = did;
        infos[i].siid = XIOT_SRV_TIMER;
        infos[i].piid = (piid == XIOT_PIID_TIMER_MAX) ? XIOT_PIID_COUNTDOWN_TIMER : piid;
        build_timer_combination(&snap[i], &vals[i]);
    }

    /* 云端消息包标识缓冲区。 */
    char ids[21] =
    {
        0
    };
    xcp_client_get_packet_id(client, ids);
    /* 全部定时器的通知消息对象。 */
    cJSON *notify = xiot_property_notify_message_create(ids, infos, vals, IOT_TIMER_MAX);
    /* 通知消息创建成功时发送并释放 JSON 对象。 */
    if (notify)
    {
        xcp_client_send(client, notify);
        cJSON_Delete(notify);
    }

    /* 释放通知使用的组合属性。 */
    /* i 遍历当前处理范围内的元素。 */
    for (int i = 0; i < IOT_TIMER_MAX; i++)
    {
        iot_timer_combination_release(&vals[i]);
    }
    app_mem_free(infos);
    app_mem_free(vals);
}
