#include "iot_alarm.h"
#include "iot_service.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_attr.h"
#include "esp_cron.h"
#include "esp_heap_caps.h"

#include "ai_cloud.h"
#include "app_event.h"
#include "app_mem.h"
#include "app_task.h"
#include "app_task_prio.h"
#include "drv_us673.h"
#include "joyinside_log.h"
#include "svc_dev_info.h"

#include "iot_cloud.h"
#include "iot_property.h"
#include "object_model.h"

/* =========================== iot_alarm 框架卡 ==========================
 * 职责：24 槽闹钟的配置、cron 调度、到点播放与云端上报，状态写入 Flash。
 *
 *   来源（入口 3）              关键链路（本模块）                    去向（出口 5）
 * ① 事件总线 2 项 ─┬─[NTP 同步]─► alarm_on_ntp_synced ─► 建 cron 任务 ► esp_cron 调度
 *                  └─[近场唤醒]─► alarm_on_near_wake ─► 停当前闹钟 ──► 写 Flash
 * ② cron 到期 ─► alarm_cron_callback ─► 事件队列 ─► alarm_worker_task
 *                 ─► alarm_event_process ─┬─► drv_us673_play_prompt_loop（本地铃声循环 5 分钟）
 *                                         ├─► ai_cloud_speak_text（语音提醒）
 *                                         └─► xcp_client_send（属性变更）
 * ③ 云端属性 ─► iot_alarm_prop_read_fill / iot_alarm_prop_write / iot_alarm_notify
 *                 ─► 槽位表 ↔ 组合值 ─► 写 Flash 或回云端
 *
 * [NTP 同步] APP_EVT_NTP_SYNCED；[近场唤醒] APP_EVT_NEAR_WAKE_WIN
 * 时序：云端写入 → 重建该槽 cron → 到期入队 → 核对仍是当前任务 → 播放 → 上报云端
 * 文件职责：iot_alarm.c 闹钟表/调度/播放/上报 | iot_timer.c 定时器同构实现
 * ====================================================================== */

#define IOT_ALARM_BLOB_MAGIC                                0x414C524DU /* Flash 数据格式标识“ALRM”。 */
#define IOT_ALARM_BLOB_VERSION                              1U /* 当前 Flash 数据格式版本。 */
#define IOT_ALARM_CRON_MIN_FIELDS                           6U /* cron 最少 6 段：秒 分 时 日 月 周。 */
#define IOT_ALARM_CRON_MAX_FIELDS                           7U /* cron 最多 7 段：第 7 段是年。 */
#define IOT_ALARM_EVENT_QUEUE_LEN                           IOT_ALARM_SLOT_COUNT /* 最多暂存每槽一次触发。 */
#define IOT_ALARM_NOTIFY_BATCH_LEN                          4U /* 每包最多四槽，限制最坏报文长度。 */
#define IOT_ALARM_PROMPT                                    "alarm.mp3" /* voice分区中的专用系统铃声。 */
#define IOT_ALARM_RING_MAX_MS                               (5U * 60U * 1000U) /* 系统铃声最长响铃 5 分钟。 */

/* 六个组合字段在完整性位图中的位置。 */
#define IOT_ALARM_FIELD_CRON                                (1U << 0)
#define IOT_ALARM_FIELD_TEXT                                (1U << 1)
#define IOT_ALARM_FIELD_ENABLE                              (1U << 2)
#define IOT_ALARM_FIELD_PLAY_MODE                           (1U << 3)
#define IOT_ALARM_FIELD_TIME_MODE                           (1U << 4)
#define IOT_ALARM_FIELD_USED                                (1U << 5)

/* 2020-01-01 0 点；墙钟晚于它才算已经同步过。 */
#define IOT_ALARM_WALL_CLOCK_READY_SEC                      1577836800

/**
 * @brief 闹钟播放模式。
 */
typedef enum
{
    IOT_ALARM_PLAY_SYSTEM = 0,                              /* 播放本地系统铃声。 */
    IOT_ALARM_PLAY_VOICE  = 1,                              /* 通过 AI 云播报提醒文本。 */
} iot_alarm_play_mode_t;

/**
 * @brief 闹钟时间模式；v1 仅写入 Flash，实际调度以 cron 为准。
 */
typedef enum
{
    IOT_ALARM_TIME_FIXED    = 1,                            /* 固定时间模式。 */
    IOT_ALARM_TIME_INTERVAL = 2,                            /* 间隔时间模式。 */
} iot_alarm_time_mode_t;

/**
 * @brief 单个槽位写入 Flash 时使用的稳定布局。
 */
typedef struct
{
    char    cron[IOT_ALARM_CRON_MAX_LEN + 1U];              /* NUL 结尾的 cron 表达式。 */
    char    text[IOT_ALARM_TEXT_MAX_LEN + 1U];              /* NUL 结尾的提醒文本。 */
    uint8_t enable;                                         /* 1 表示参与 cron 调度。 */
    uint8_t play_mode;                                      /* iot_alarm_play_mode_t。 */
    uint8_t time_mode;                                      /* iot_alarm_time_mode_t。 */
    uint8_t used;                                           /* 1 表示该槽位至少触发过一次。 */
} iot_alarm_slot_t;

/**
 * @brief 带格式标识、写入 Flash 的完整闹钟数据。
 */
typedef struct
{
    uint32_t         magic;                                 /* Flash 数据格式魔数。 */
    uint16_t         version;                               /* Flash 数据格式版本。 */
    uint16_t         slot_count;                            /* 写入时的槽位数量。 */
    iot_alarm_slot_t slots[IOT_ALARM_SLOT_COUNT];           /* 固定 24 槽闹钟表。 */
} iot_alarm_blob_t;

/**
 * @brief cron 回调投递给工作任务的轻量事件。
 */
typedef struct
{
    uint8_t slot;                                           /* 触发的槽位索引。 */
    int     job_id;                                         /* cron 任务标识，用于丢弃配置替换前的旧事件。 */
} iot_alarm_event_t;

/* 一次闹钟属性写入的现场：槽位、解析结果、候选数据和待接手的 cron 任务。 */
typedef struct
{
    int               slot;                                 /* 外层 PIID 对应的槽位索引。 */
    iot_alarm_slot_t  parsed;                               /* 完整解析并校验后的候选槽位。 */
    iot_alarm_blob_t *candidate;                            /* 待写入 Flash 的候选完整表。 */
    cron_job         *replacement;                          /* 写入成功后由槽位表持有的新 cron 任务。 */
} alarm_write_ctx_t;

/* 一次全量闹钟通知的现场：快照、通知数组和设备标识。 */
typedef struct
{
    iot_alarm_blob_t *snapshot;                             /* 锁内复制的完整闹钟表。 */
    xiot_prop_info_t *infos;                                /* 通知属性标识数组。 */
    xiot_prop_val_t  *values;                               /* 通知组合值数组。 */
    uint32_t          built_count;                          /* 已构造成功的组合值数量。 */
    char              did[DEV_DID_MAX_LEN];               /* 设备 DID 缓冲区。 */
} alarm_notify_ctx_t;

static const char *TAG = "iot_alarm";                       /* 日志模块标签。 */

static EXT_RAM_BSS_ATTR iot_alarm_blob_t s_alarm_blob;      /* 闹钟状态与待写 Flash 数据的唯一真值源 */
static cron_job         *s_cron_jobs[IOT_ALARM_SLOT_COUNT]; /* 各槽当前生效的 cron 任务。 */
static uint8_t           s_slot_ids[IOT_ALARM_SLOT_COUNT];  /* cron 回调使用的稳定槽位编号。 */
static SemaphoreHandle_t s_alarm_lock;                      /* 保护状态表、任务句柄及 Flash 写入操作。 */
static QueueHandle_t     s_alarm_queue;                     /* cron 到播放工作任务的事件队列。 */
static TaskHandle_t      s_alarm_worker;                    /* 专用播放与状态上报任务句柄。 */
static bool              s_alarm_started;                   /* 模块是否完成初始化。 */
static bool              s_alarm_time_ready;                /* 系统时间同步后才允许创建cron任务。 */
static int               s_last_triggered_slot = -1;        /* 最近触发且可由产品按键禁用的闹钟槽位。 */

/* 闹钟播放工作任务。 */
static void alarm_worker_task(void *arg);

/* 闹钟播放工作任务的创建参数。 */
static const app_task_spec_t s_alarm_worker_spec =
{
    .name        = "iot_alarm",
    .fn          = alarm_worker_task,
    .stack_bytes = APP_TASK_STACK_TIMER_SCHED,
    .priority    = APP_TASK_PRIO_TIMER_SCHED,
    .core_id     = APP_TASK_CORE_ANY,
    .caps        = MALLOC_CAP_SPIRAM,                       /* 使用 PSRAM 栈 */
};

/**
 * @brief 将外层 PIID 映射到固定槽位。
 * @param[in] piid 外层闹钟属性标识。
 * @return 有效时返回 0..23；否则返回 -1。
 */
static int alarm_slot_for_piid(uint32_t piid)
{
    /* PIID 必须同时满足下界 10 和上界 33。 */
    if (piid < AC_PIID_ALARM_1 || piid > AC_PIID_ALARM_24)
    {
        return -1;
    }

    return (int)(piid - AC_PIID_ALARM_1);
}

/**
 * @brief 初始化一份空闹钟表。
 * @param[out] blob 待初始化的完整 Flash 数据。
 * @return 无。
 */
static void alarm_blob_set_defaults(iot_alarm_blob_t *blob)
{
    memset(blob, 0, sizeof(*blob));
    blob->magic = IOT_ALARM_BLOB_MAGIC;
    blob->version = IOT_ALARM_BLOB_VERSION;
    blob->slot_count = IOT_ALARM_SLOT_COUNT;

    /* slot 遍历并设置物模型要求的默认固定时间模式。 */
    for (uint32_t slot = 0; slot < IOT_ALARM_SLOT_COUNT; slot++)
    {
        blob->slots[slot].time_mode = IOT_ALARM_TIME_FIXED;
    }
}

/**
 * @brief 校验字符串在固定缓冲区内存在 NUL。
 * @param[in] text 待校验字符串缓冲区。
 * @param[in] capacity 包含 NUL 的缓冲区容量。
 * @return 存在 NUL 返回 true，否则返回 false。
 */
static bool alarm_string_is_terminated(const char *text, size_t capacity)
{
    /* 文本指针为空或容量为零时不存在有效字符串。 */
    if (!text || capacity == 0U)
    {
        return false;
    }

    return memchr(text, '\0', capacity) != NULL;
}

/**
 * @brief 复制 cron 文本并统一空白：去掉首尾空白，连续空白压成一个空格。
 * @param[in] expression 云端下发的 cron 文本。
 * @param[out] out 接收规范化结果的缓冲区。
 * @param[in] capacity 缓冲区容量，含结尾 NUL。
 * @return 规范化成功返回 true；文本、缓冲区无效或结果超容量返回 false。
 */
static bool alarm_cron_copy_normalized(const char *expression, char *out, size_t capacity)
{
    /* 前置条件：源文本、目标缓冲和容量都必须有效。 */
    if (!expression || !out || capacity == 0U)
    {
        return false;
    }

    size_t used = 0U;           /* 已写入目标缓冲的字节数。 */
    bool pending_space = false; /* 已跳过一个空白，等下一个非空白决定是否补空格。 */
    for (const char *cursor = expression; *cursor != '\0'; cursor++)
    {
        /* 首尾空白直接丢弃，段之间只保留一个空格。 */
        if (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' || *cursor == '\n')
        {
            pending_space = (used > 0U);
            continue;
        }
        /* 中间补一个空格，并给结尾 NUL 留位置。 */
        if (pending_space)
        {
            if (used + 1U >= capacity)
            {
                return false;
            }
            out[used++] = ' ';
            pending_space = false;
        }
        /* 段内字符同样给结尾 NUL 留位置。 */
        if (used + 1U >= capacity)
        {
            return false;
        }
        out[used++] = *cursor;
    }
    out[used] = '\0';
    return true;
}

/**
 * @brief 校验规范化后的 cron 段数是 6 或 7 段。
 * @param[in] normalized 已统一空白的 cron 文本。
 * @return 段数在允许范围内返回 true，否则返回 false。
 */
static bool alarm_cron_field_count_is_valid(const char *normalized)
{
    /* 前置条件：空文本没有可数的段。 */
    if (!normalized || normalized[0] == '\0')
    {
        return false;
    }

    uint32_t fields = 1U; /* 非空文本至少有 1 段。 */
    /* 规范化后段之间只有单个空格，数空格数即可。 */
    for (const char *cursor = normalized; *cursor != '\0'; cursor++)
    {
        if (*cursor == ' ')
        {
            fields++;
        }
    }
    return fields >= IOT_ALARM_CRON_MIN_FIELDS && fields <= IOT_ALARM_CRON_MAX_FIELDS;
}

/**
 * @brief 校验 cron 表达式：空白规范化后必须是 6 或 7 段，且能被 esp_cron 解析器解析。
 * @param[in] expression 云端下发的 cron 文本。
 * @return 表达式合法返回 true，否则返回 false。
 */
static bool alarm_cron_is_valid(const char *expression)
{
    char normalized[IOT_ALARM_CRON_MAX_LEN + 1U] = { 0 }; /* 空白规范化后的表达式。 */

    /* 前置条件：空表达式不能创建启用的 cron 任务。 */
    if (!expression || expression[0] == '\0')
    {
        return false;
    }
    /* 尾随空格、连续空格和少于 6 段的文本都在这里被拒绝。 */
    if (!alarm_cron_copy_normalized(expression, normalized, sizeof(normalized)))
    {
        return false;
    }
    if (!alarm_cron_field_count_is_valid(normalized))
    {
        return false;
    }

    cron_job probe; /* 仅用于调用公开解析接口的临时任务对象。 */
    memset(&probe, 0, sizeof(probe));
    return cron_job_load_expression(&probe, normalized) == 0;
}

/* cron 和提醒文本必须在固定缓冲区内以 NUL 结尾。 */
static bool alarm_slot_strings_terminated(const iot_alarm_slot_t *slot)
{
    return alarm_string_is_terminated(slot->cron, sizeof(slot->cron)) &&
           alarm_string_is_terminated(slot->text, sizeof(slot->text));
}

/* 写入 Flash 的布尔字段只能为 0/1，两个模式字段只能取枚举里的值。 */
static bool alarm_slot_modes_valid(const iot_alarm_slot_t *slot)
{
    if (slot->enable > 1U || slot->used > 1U)
    {
        return false;
    }
    if (slot->play_mode != IOT_ALARM_PLAY_SYSTEM && slot->play_mode != IOT_ALARM_PLAY_VOICE)
    {
        return false;
    }
    if (slot->time_mode != IOT_ALARM_TIME_FIXED && slot->time_mode != IOT_ALARM_TIME_INTERVAL)
    {
        return false;
    }
    return true;
}

/* 语音提醒必须有非空文本；非空 cron 必须可解析；启用槽位不得用空 cron。 */
static bool alarm_slot_content_valid(const iot_alarm_slot_t *slot)
{
    /* 语音提醒没有文本时触发后无法播报。 */
    if (slot->play_mode == IOT_ALARM_PLAY_VOICE && slot->text[0] == '\0')
    {
        return false;
    }
    /* 非空 cron 必须能解析。 */
    if (slot->cron[0] != '\0' && !alarm_cron_is_valid(slot->cron))
    {
        return false;
    }
    /* 启用槽位不允许空 cron。 */
    if (slot->enable != 0U && slot->cron[0] == '\0')
    {
        return false;
    }
    return true;
}

/**
 * @brief 校验一个 Flash 中保存的槽位的范围和字符串边界。
 * @param[in] slot 待校验槽位。
 * @return 完整合法返回 true，否则返回 false。
 */
static bool alarm_slot_is_valid(const iot_alarm_slot_t *slot)
{
    /* 前置条件：槽位为空时无法校验。 */
    if (!slot)
    {
        return false;
    }
    if (!alarm_slot_strings_terminated(slot))
    {
        return false;
    }
    if (!alarm_slot_modes_valid(slot))
    {
        return false;
    }
    return alarm_slot_content_valid(slot);
}

/**
 * @brief 校验完整的 Flash 数据。
 * @param[in] blob 待校验数据。
 * @return 格式和全部槽位合法返回 true，否则返回 false。
 */
static bool alarm_blob_is_valid(const iot_alarm_blob_t *blob)
{
    /* 魔数、版本或槽位数量任一不匹配时拒绝该数据。 */
    if (!blob || blob->magic != IOT_ALARM_BLOB_MAGIC ||
        blob->version != IOT_ALARM_BLOB_VERSION || blob->slot_count != IOT_ALARM_SLOT_COUNT)
    {
        return false;
    }

    /* slot 遍历并校验每个 Flash 中保存的槽位。 */
    for (uint32_t slot = 0; slot < IOT_ALARM_SLOT_COUNT; slot++)
    {
        /* 任一槽位非法时拒绝整份数据，避免部分恢复。 */
        if (!alarm_slot_is_valid(&blob->slots[slot]))
        {
            return false;
        }
    }

    return true;
}

/**
 * @brief 将完整闹钟表写入 Flash。
 * @param[in] blob 待写入 Flash 的数据。
 * @return 成功返回 ESP_OK，否则返回存储错误。
 */
static esp_err_t alarm_blob_write_flash(const iot_alarm_blob_t *blob)
{
    /* 数据为空时拒绝写入 Flash。 */
    if (!blob)
    {
        return ESP_ERR_INVALID_ARG;
    }

    return dev_info_set(KV_ALARM_CONFIG, blob, sizeof(*blob));
}

/**
 * @brief 在持有闹钟锁时更新一个槽位，并将完整闹钟表写入 Flash。
 * @param[in] slot 待更新的槽位索引。
 * @param[in] alarm 待写入的完整槽位数据。
 * @return 成功返回 ESP_OK；参数、内存或 Flash 写入失败返回对应错误。
 */
static esp_err_t alarm_slot_write_flash_locked(uint32_t slot, const iot_alarm_slot_t *alarm)
{
    /* 槽位越界或输入为空时拒绝修改。 */
    if (slot >= IOT_ALARM_SLOT_COUNT || !alarm)
    {
        return ESP_ERR_INVALID_ARG;
    }

    iot_alarm_blob_t *candidate = app_mem_alloc_psram(sizeof(*candidate)); /* 包含单槽修改的候选完整表。 */
    /* 候选表分配失败时保持当前内存状态和 Flash 数据不变。 */
    if (!candidate)
    {
        return ESP_ERR_NO_MEM;
    }

    memcpy(candidate, &s_alarm_blob, sizeof(*candidate));
    candidate->slots[slot] = *alarm;
    esp_err_t err = alarm_blob_write_flash(candidate); /* 完整闹钟表写入 Flash 的结果。 */
    /* 仅在写入 Flash 成功后发布新的内存状态。 */
    if (err == ESP_OK)
    {
        memcpy(&s_alarm_blob, candidate, sizeof(s_alarm_blob));
    }
    app_mem_free(candidate);
    return err;
}

/**
 * @brief 从 NVS 恢复完整闹钟表，无效数据回退为空表。
 * @return 成功恢复或写入默认表返回 ESP_OK；默认表写入失败返回存储错误。
 */
static esp_err_t alarm_blob_load(void)
{
    iot_alarm_blob_t *loaded = app_mem_calloc_psram(1, sizeof(*loaded)); /* NVS读取的候选完整数据。 */
    /* 候选表无法分配时返回内存不足，避免在初始化任务栈放置大对象。 */
    if (!loaded)
    {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = dev_info_get(KV_ALARM_CONFIG, (char *)loaded, sizeof(*loaded)); /* NVS读取结果。 */
    /* NVS数据存在且通过完整校验时采用该数据。 */
    if (err == ESP_OK && alarm_blob_is_valid(loaded))
    {
        memcpy(&s_alarm_blob, loaded, sizeof(s_alarm_blob));
        app_mem_free(loaded);
        return ESP_OK;
    }

    app_mem_free(loaded);
    alarm_blob_set_defaults(&s_alarm_blob);
    joyinside_log_warn(TAG, "Alarm blob missing or invalid, reset defaults");
    return alarm_blob_write_flash(&s_alarm_blob);
}

/**
 * @brief cron 回调，仅投递槽位与任务身份，不执行播放或 Flash 写入。
 * @param[in] job 已触发的 cron 任务。
 * @return 无。
 */
static void alarm_cron_callback(cron_job *job)
{
    /* 任务、槽位数据或事件队列缺失时不能投递。 */
    if (!job || !job->data || !s_alarm_queue)
    {
        return;
    }

    const uint8_t slot = *(const uint8_t *)job->data; /* 由稳定槽位编号表提供的索引。 */
    /* 槽位索引越界时拒绝投递。 */
    if (slot >= IOT_ALARM_SLOT_COUNT)
    {
        return;
    }

    const iot_alarm_event_t event =
    {
        .slot = slot,
        .job_id = job->id,
    }; /* 供工作任务验证新旧配置的轻量事件。 */
    /* 本模块队列满时记录明确错误，避免静默丢失触发。 */
    if (xQueueSend(s_alarm_queue, &event, 0) != pdTRUE)
    {
        joyinside_log_err(TAG, "Alarm event queue full: slot=%u", (unsigned)slot);
    }
}

/**
 * @brief 空白规范化后为槽位创建 cron 任务。
 * @param[in] slot 槽位索引。
 * @param[in] expression 云端下发的 cron 文本，允许首尾和连续空白。
 * @return 创建成功返回任务指针；文本非法或内存不足返回 NULL。
 */
static cron_job *alarm_cron_job_create(uint32_t slot, const char *expression)
{
    char normalized[IOT_ALARM_CRON_MAX_LEN + 1U] = { 0 }; /* 交给 esp_cron 的规范化表达式。 */

    /* 前置条件：规范化失败说明表达式本身不合法，不能建任务。 */
    if (!alarm_cron_copy_normalized(expression, normalized, sizeof(normalized)))
    {
        return NULL;
    }
    return cron_job_create(normalized, alarm_cron_callback, &s_slot_ids[slot]);
}

/**
 * @brief 为指定槽位创建启用的 cron 任务。
 * @param[in] slot 槽位索引。
 * @param[in] alarm 待调度槽位配置。
 * @return 成功或未启用返回 ESP_OK；创建失败返回 ESP_ERR_NO_MEM。
 */
static esp_err_t alarm_schedule_create_locked(uint32_t slot, const iot_alarm_slot_t *alarm)
{
    /* 槽位越界或配置为空时拒绝创建。 */
    if (slot >= IOT_ALARM_SLOT_COUNT || !alarm)
    {
        return ESP_ERR_INVALID_ARG;
    }
    /* 禁用槽位无需创建 cron 任务。 */
    if (alarm->enable == 0U)
    {
        s_cron_jobs[slot] = NULL;
        return ESP_OK;
    }

    /* 新的槽位 cron 任务。 */
    cron_job *job = alarm_cron_job_create(slot, alarm->cron);
    /* cron 任务分配或注册失败时保持槽位无任务。 */
    if (!job)
    {
        s_cron_jobs[slot] = NULL;
        joyinside_log_err(TAG, "Create cron job failed: slot=%u", (unsigned)slot);
        return ESP_ERR_NO_MEM;
    }

    s_cron_jobs[slot] = job;
    return ESP_OK;
}

/**
 * @brief 销毁指定槽位当前的 cron 任务。
 * @param[in] slot 槽位索引。
 * @return 无。
 */
static void alarm_schedule_destroy_locked(uint32_t slot)
{
    /* 槽位越界或没有任务时无需销毁。 */
    if (slot >= IOT_ALARM_SLOT_COUNT || !s_cron_jobs[slot])
    {
        return;
    }

    cron_job *job = s_cron_jobs[slot]; /* 待销毁的旧 cron 任务。 */
    s_cron_jobs[slot] = NULL;
    (void)cron_job_destroy(job);
}

/* 销毁全部槽位的 cron 任务。 */
static void alarm_schedule_destroy_all(void)
{
    for (uint32_t slot = 0; slot < IOT_ALARM_SLOT_COUNT; slot++)
    {
        alarm_schedule_destroy_locked(slot);
    }
}

/* 分配组合属性容器及其元信息、值数组；任一失败都释放全部内存并返回 NULL。 */
static xiot_props_t *alarm_combination_alloc(void)
{
    xiot_props_t *props = app_mem_calloc_psram(1, sizeof(*props)); /* 组合属性容器。 */

    /* 组合属性容器分配失败时返回内存错误。 */
    if (!props)
    {
        return NULL;
    }

    props->infos = app_mem_calloc_psram(ALARM_COMBINATION_NUM, sizeof(*props->infos));
    props->vals = app_mem_calloc_psram(ALARM_COMBINATION_NUM, sizeof(*props->vals));
    /* 元信息数组或值数组任一分配失败时释放全部内存。 */
    if (!props->infos || !props->vals)
    {
        app_mem_free(props->infos);
        app_mem_free(props->vals);
        app_mem_free(props);
        return NULL;
    }
    props->prop_cnt = ALARM_COMBINATION_NUM;
    return props;
}

/* 复制 cron 和提醒文本，并填满六个组合字段；字符串复制失败时返回 false。 */
static bool alarm_combination_fill(xiot_props_t *props, const iot_alarm_slot_t *alarm)
{
    char *cron = app_mem_strdup_psram(alarm->cron); /* 组合值持有的 cron 副本。 */
    char *text = app_mem_strdup_psram(alarm->text); /* 组合值持有的提醒文本副本。 */

    /* 任一字符串副本分配失败时释放已分配的部分。 */
    if (!cron || !text)
    {
        app_mem_free(cron);
        app_mem_free(text);
        return false;
    }

    props->infos[0].piid = AC_PIID_ALARM_CRON;
    props->vals[0].type = XIOT_PROPERTY_TYPE_STRING;
    props->vals[0].s = cron;

    props->infos[1].piid = AC_PIID_ALARM_TEXT;
    props->vals[1].type = XIOT_PROPERTY_TYPE_STRING;
    props->vals[1].s = text;

    props->infos[2].piid = AC_PIID_ALARM_ENABLE;
    props->vals[2].type = XIOT_PROPERTY_TYPE_BOOL;
    props->vals[2].u = alarm->enable;

    props->infos[3].piid = AC_PIID_ALARM_PLAY_MODE;
    props->vals[3].type = XIOT_PROPERTY_TYPE_UINT8;
    props->vals[3].u = alarm->play_mode;

    props->infos[4].piid = AC_PIID_ALARM_TIME_MODE;
    props->vals[4].type = XIOT_PROPERTY_TYPE_UINT8;
    props->vals[4].u = alarm->time_mode;

    props->infos[5].piid = AC_PIID_ALARM_USED;
    props->vals[5].type = XIOT_PROPERTY_TYPE_BOOL;
    props->vals[5].u = alarm->used;
    return true;
}

/**
 * @brief 构造一个槽位的 COMBINATION 属性值。
 * @param[in] alarm 槽位快照。
 * @param[out] out_val 接收组合值和动态内存。
 * @return 成功返回 ESP_OK；参数或内存错误返回对应错误。
 */
static esp_err_t alarm_combination_build(const iot_alarm_slot_t *alarm, xiot_prop_val_t *out_val)
{
    /* 前置条件：输入槽位或输出值为空时拒绝构造。 */
    if (!alarm || !out_val)
    {
        return ESP_ERR_INVALID_ARG;
    }

    /* 第 1 步：分配组合属性容器。 */
    xiot_props_t *props = alarm_combination_alloc(); /* 组合属性容器。 */
    if (!props)
    {
        return ESP_ERR_NO_MEM;
    }

    /* 第 2 步：复制字符串并填六个字段，失败时释放整个容器。 */
    if (!alarm_combination_fill(props, alarm))
    {
        app_mem_free(props->infos);
        app_mem_free(props->vals);
        app_mem_free(props);
        return ESP_ERR_NO_MEM;
    }

    /* 收尾：组合值交给调用方，内存由 iot_alarm_combination_release 释放。 */
    out_val->type = XIOT_PROPERTY_TYPE_COMBINATION;
    out_val->p = props;
    return ESP_OK;
}

/* 逐项释放组合值里本模块分配的字符串缓冲区。 */
static void alarm_combination_free_strings(xiot_props_t *props)
{
    /* index 遍历组合值中的动态字符串。 */
    for (int index = 0; index < props->prop_cnt; index++)
    {
        /* 仅字符串类型持有本模块分配的字符缓冲区。 */
        if (props->vals[index].type == XIOT_PROPERTY_TYPE_STRING)
        {
            app_mem_free(props->vals[index].s);
            props->vals[index].s = NULL;
        }
    }
}

/**
 * @brief 释放本模块构造的闹钟组合属性。
 * @param[in,out] val 待释放组合值。
 * @return 无。
 */
void iot_alarm_combination_release(xiot_prop_val_t *val)
{
    /* 输入为空、类型不是组合值或容器为空时无需释放。 */
    if (!val || val->type != XIOT_PROPERTY_TYPE_COMBINATION || !val->p)
    {
        return;
    }

    xiot_props_t *props = val->p; /* 待释放的组合属性容器。 */
    /* 值数组存在时逐项释放字符串字段。 */
    if (props->vals)
    {
        alarm_combination_free_strings(props);
    }

    app_mem_free(props->infos);
    app_mem_free(props->vals);
    app_mem_free(props);
    val->p = NULL;
    val->type = XIOT_PROPERTY_TYPE_UNKOWN;
}

/* 把一条闹钟属性变更发给云端；消息构造失败时直接跳过。 */
static void alarm_send_change(void *client, const char *did, uint16_t piid,
                              const xiot_prop_val_t *value)
{
    xiot_prop_info_t info = { 0 }; /* 待上报属性标识。 */
    info.did = did;
    info.siid = AC_SRV_ALARM;
    info.piid = piid;

    char packet_id[IOT_PACKET_ID_MAX] = { 0 }; /* 云端消息包标识。 */
    xcp_client_get_packet_id(client, packet_id);

    cJSON *message = xiot_property_change_message_create(packet_id, &info,
                                                         (xiot_prop_val_t *)value, 1);
    /* JSON 消息创建成功时发送并释放。 */
    if (message)
    {
        xcp_client_send(client, message);
        cJSON_Delete(message);
    }
}

/**
 * @brief 上报单个闹钟槽位的最新状态。
 * @param[in] slot 槽位索引。
 * @param[in] alarm 已写入 Flash 的槽位快照。
 * @return 无。
 */
static void alarm_report_change(uint32_t slot, const iot_alarm_slot_t *alarm)
{
    xiot_prop_val_t value = { 0 };        /* 待上报的组合属性值。 */
    char did[DEV_DID_MAX_LEN] = { 0 };   /* 设备 DID 缓冲区。 */
    void *client = iot_cloud_get_client();  /* 当前 IoT 云客户端句柄。 */

    /* 前置条件：槽位越界或快照为空时拒绝上报。 */
    if (slot >= IOT_ALARM_SLOT_COUNT || !alarm)
    {
        return;
    }

    /* 前置条件：客户端不存在或链路未连接时跳过本次上报。 */
    if (!client || !iot_cloud_is_connected())
    {
        return;
    }

    /* 前置条件：DID 读取失败时无法构造合法属性标识。 */
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK)
    {
        return;
    }

    /* 第 1 步：构造组合值，构造失败就终止本次上报。 */
    if (alarm_combination_build(alarm, &value) != ESP_OK)
    {
        return;
    }

    /* 第 2 步：发属性变更消息，最后释放组合值。 */
    alarm_send_change(client, did, (uint16_t)(AC_PIID_ALARM_1 + slot), &value);
    iot_alarm_combination_release(&value);
}

/* 首次触发：把 used=1 写进 Flash；写失败也只更新内存，闹钟仍要按时播放。 */
static void alarm_event_mark_used(uint32_t slot, iot_alarm_slot_t *snapshot)
{
    iot_alarm_slot_t triggered = *snapshot; /* 首次触发后 used=1 的候选槽位。 */
    triggered.used = 1U;

    esp_err_t err = alarm_slot_write_flash_locked(slot, &triggered); /* used 写入 Flash 的结果。 */
    if (err != ESP_OK)
    {
        s_alarm_blob.slots[slot].used = 1U;
        joyinside_log_err(TAG, "Write trigger to Flash failed: slot=%u err=%s",
                          (unsigned)slot, esp_err_to_name(err));
    }
    *snapshot = s_alarm_blob.slots[slot];
}

/* 记下这次触发对应的槽位快照，首次触发时顺手把 used 写进 Flash。 */
static void alarm_event_take_snapshot(uint32_t slot, iot_alarm_slot_t *snapshot)
{
    *snapshot = s_alarm_blob.slots[slot];

    /* used 已写入 Flash 的周期闹钟直接播放，避免每次触发重写整份 Flash。 */
    if (snapshot->used == 0U)
    {
        alarm_event_mark_used(slot, snapshot);
    }
}

/* 持锁确认事件对应当前启用的 cron 任务，确认通过时把槽位快照带出。 */
static bool alarm_event_accept(const iot_alarm_event_t *event, iot_alarm_slot_t *snapshot)
{
    bool accepted = false; /* 事件是否对应当前启用的 cron 任务。 */

    xSemaphoreTake(s_alarm_lock, portMAX_DELAY);
    cron_job *active_job = s_cron_jobs[event->slot]; /* 当前槽位生效的 cron 任务。 */
    /* 任务存在且身份匹配，才可能是当前配置的触发。 */
    if (active_job && active_job->id == event->job_id)
    {
        /* 槽位仍在启用状态时接受这次触发。 */
        if (s_alarm_blob.slots[event->slot].enable != 0U)
        {
            alarm_event_take_snapshot(event->slot, snapshot);
            accepted = true;
        }
    }
    /* 已接受的触发成为产品停止按键当前应禁用的闹钟槽位。 */
    if (accepted)
    {
        s_last_triggered_slot = event->slot;
    }
    xSemaphoreGive(s_alarm_lock);
    return accepted;
}

/* 按播放模式执行：系统铃声走本地提示音队列，语音模式走 AI 云文本播报。 */
static void alarm_event_play(uint32_t slot, const iot_alarm_slot_t *snapshot)
{
    /* 系统铃声模式调用本地提示音队列。 */
    if (snapshot->play_mode == IOT_ALARM_PLAY_SYSTEM)
    {
        /* 上一轮闹钟可能还在响，先让它在当前这一遍结束后停住。 */
        drv_us673_stop_prompt_loop();

        /* 到点后循环响铃，5 分钟后或被唤醒/云端禁用时结束。 */
        if (!drv_us673_play_prompt_loop(IOT_ALARM_PROMPT, IOT_ALARM_RING_MAX_MS))
        {
            joyinside_log_err(TAG, "System alarm playback failed: slot=%u", (unsigned)slot);
        }
        return;
    }

    /* 语音提醒模式把提醒文本交给 AI 云播报，失败时记录错误。 */
    if (snapshot->play_mode == IOT_ALARM_PLAY_VOICE)
    {
        esp_err_t speak_err = ai_cloud_speak_text(snapshot->text); /* 云端文本播报请求结果。 */
        if (speak_err != ESP_OK)
        {
            joyinside_log_err(TAG, "Voice alarm playback failed: slot=%u err=%s",
                              (unsigned)slot, esp_err_to_name(speak_err));
        }
    }
}

/**
 * @brief 处理一次已验证的闹钟触发。
 * @param[in] event cron 回调投递的槽位事件。
 * @return 无。
 */
static void alarm_event_process(const iot_alarm_event_t *event)
{
    iot_alarm_slot_t snapshot = { 0 }; /* 验证通过后用于播放和上报的槽位快照。 */

    /* 前置条件：事件为空或槽位越界时拒绝处理。 */
    if (!event || event->slot >= IOT_ALARM_SLOT_COUNT)
    {
        return;
    }

    /* 第 1 步：持锁确认事件对应当前启用的 cron 任务，不接受的触发直接丢弃。 */
    if (!alarm_event_accept(event, &snapshot))
    {
        return;
    }

    /* 第 2 步：按播放模式播音，然后向云端上报已触发的状态。 */
    alarm_event_play(event->slot, &snapshot);
    alarm_report_change(event->slot, &snapshot);
}

/**
 * @brief 闹钟专用工作任务，串行执行 Flash 写入、播放和上报。
 * @param[in] arg 任务参数，本实现未使用。
 * @return 无。
 */
static void alarm_worker_task(void *arg)
{
    (void)arg;
    iot_alarm_event_t event; /* 当前接收的 cron 触发事件。 */

    while (1)
    {
        /* 收到完整事件后在任务上下文执行可能阻塞的业务。 */
        if (xQueueReceive(s_alarm_queue, &event, portMAX_DELAY) == pdTRUE)
        {
            alarm_event_process(&event);
        }
    }
}

/* 按 Flash 里的配置创建全部 cron 任务并启动调度器；失败时销毁本轮建好的任务。 */
static esp_err_t alarm_schedule_start_locked(void)
{
    esp_err_t err = ESP_OK; /* 首次按 Flash 配置创建任务的结果。 */

    /* 第 1 步：逐槽创建启用的 cron 任务，任一失败就停止。 */
    for (uint32_t slot = 0; slot < IOT_ALARM_SLOT_COUNT; slot++)
    {
        err = alarm_schedule_create_locked(slot, &s_alarm_blob.slots[slot]);
        /* 任一任务创建失败时停止继续恢复。 */
        if (err != ESP_OK)
        {
            break;
        }
    }

    /* 第 2 步：全部任务创建成功后启动全局调度器。 */
    if (err == ESP_OK && cron_start() != 0)
    {
        err = ESP_FAIL;
    }
    if (err == ESP_OK)
    {
        s_alarm_time_ready = true;
        joyinside_log_info(TAG, "Alarm scheduler started after NTP sync");
        return ESP_OK;
    }

    /* 收尾：创建或启动失败时销毁本轮建好的任务，等下一个 NTP 事件重试。 */
    alarm_schedule_destroy_all();
    return err;
}

/**
 * @brief 在系统时间同步后首次创建调度任务，后续同步统一重算期限。
 * @param[in] event NTP同步事件，本函数不读取时间负载。
 * @param[in] ctx 订阅上下文，本函数未使用。
 * @return 无。
 */
static void alarm_on_ntp_synced(const app_event_t *event, void *ctx)
{
    (void)event;
    (void)ctx;

    /* 前置条件：模块未完成初始化时忽略提前到达的时间事件。 */
    if (!s_alarm_started || !s_alarm_lock)
    {
        return;
    }

    xSemaphoreTake(s_alarm_lock, portMAX_DELAY);
    /* 调度器已启动时只重算全部任务期限，适配后续校时。 */
    if (s_alarm_time_ready)
    {
        cron_job_reschedule_all();
        xSemaphoreGive(s_alarm_lock);
        return;
    }

    /* 首次拿到有效墙钟：按 Flash 配置建任务并启动调度器。 */
    esp_err_t err = alarm_schedule_start_locked(); /* 首次恢复调度的结果。 */
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "Alarm scheduler start failed: %s", esp_err_to_name(err));
    }
    xSemaphoreGive(s_alarm_lock);
}

/**
 * @brief 在任意有效唤醒词胜出后停止当前闹钟的后续调度。
 * @param[in] event 近场唤醒胜出事件，本函数不读取负载。
 * @param[in] ctx 订阅上下文，本函数未使用。
 * @return 无。
 */
static void alarm_on_near_wake(const app_event_t *event, void *ctx)
{
    (void)event;
    (void)ctx;

    esp_err_t err = iot_service_stop_alarm(); /* 本次唤醒停止当前闹钟的结果。 */
    /* 没有已触发闹钟属于普通唤醒，仅记录真正的停止失败。 */
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE)
    {
        joyinside_log_warn(TAG, "Stop alarm on wake failed: %s", esp_err_to_name(err));
    }
}

/* 校验有界字符串字段并复制到固定缓冲区；类型不对、指针空或超长都算非法。 */
static esp_err_t alarm_copy_bounded_string(const xiot_prop_val_t *field, char *dst, size_t max_len)
{
    if (field->type != XIOT_PROPERTY_TYPE_STRING || !field->s)
    {
        return ESP_ERR_INVALID_ARG;
    }

    size_t length = strnlen(field->s, max_len + 1U); /* 字段的有界字节长度。 */
    /* 超过字段上限时拒绝输入。 */
    if (length > max_len)
    {
        return ESP_ERR_INVALID_ARG;
    }
    memcpy(dst, field->s, length + 1U);
    return ESP_OK;
}

/* 校验 BOOL 字段并取值，只接受 0 和 1。 */
static esp_err_t alarm_take_bool(const xiot_prop_val_t *field, uint8_t *out)
{
    if (field->type != XIOT_PROPERTY_TYPE_BOOL)
    {
        return ESP_ERR_INVALID_ARG;
    }
    if (field->u > 1U)
    {
        return ESP_ERR_INVALID_ARG;
    }
    *out = (uint8_t)field->u;
    return ESP_OK;
}

/* 校验 INT32 模式字段并取值，取值范围由调用方给出。 */
static esp_err_t alarm_take_mode(const xiot_prop_val_t *field, int32_t min, int32_t max, uint8_t *out)
{
    if (field->type != XIOT_PROPERTY_TYPE_INT32)
    {
        return ESP_ERR_INVALID_ARG;
    }
    if (field->i < min || field->i > max)
    {
        return ESP_ERR_INVALID_ARG;
    }
    *out = (uint8_t)field->i;
    return ESP_OK;
}

/* 解析 cron 字段，合法时返回它在完整性位图中的位置。 */
static uint32_t alarm_parse_cron(const xiot_prop_val_t *field, iot_alarm_slot_t *alarm)
{
    if (alarm_copy_bounded_string(field, alarm->cron, IOT_ALARM_CRON_MAX_LEN) != ESP_OK)
    {
        return 0U;
    }
    return IOT_ALARM_FIELD_CRON;
}

/* 解析提醒文本字段，合法时返回它在完整性位图中的位置。 */
static uint32_t alarm_parse_text(const xiot_prop_val_t *field, iot_alarm_slot_t *alarm)
{
    if (alarm_copy_bounded_string(field, alarm->text, IOT_ALARM_TEXT_MAX_LEN) != ESP_OK)
    {
        return 0U;
    }
    return IOT_ALARM_FIELD_TEXT;
}

/* 解析 enable 字段，合法时返回它在完整性位图中的位置。 */
static uint32_t alarm_parse_enable(const xiot_prop_val_t *field, iot_alarm_slot_t *alarm)
{
    if (alarm_take_bool(field, &alarm->enable) != ESP_OK)
    {
        return 0U;
    }
    return IOT_ALARM_FIELD_ENABLE;
}

/* 解析播放模式字段，合法时返回它在完整性位图中的位置。 */
static uint32_t alarm_parse_play_mode(const xiot_prop_val_t *field, iot_alarm_slot_t *alarm)
{
    if (alarm_take_mode(field, IOT_ALARM_PLAY_SYSTEM, IOT_ALARM_PLAY_VOICE, &alarm->play_mode) != ESP_OK)
    {
        return 0U;
    }
    return IOT_ALARM_FIELD_PLAY_MODE;
}

/* 解析时间模式字段，合法时返回它在完整性位图中的位置。 */
static uint32_t alarm_parse_time_mode(const xiot_prop_val_t *field, iot_alarm_slot_t *alarm)
{
    if (alarm_take_mode(field, IOT_ALARM_TIME_FIXED, IOT_ALARM_TIME_INTERVAL, &alarm->time_mode) != ESP_OK)
    {
        return 0U;
    }
    return IOT_ALARM_FIELD_TIME_MODE;
}

/* 解析 used 字段，合法时返回它在完整性位图中的位置。 */
static uint32_t alarm_parse_used(const xiot_prop_val_t *field, iot_alarm_slot_t *alarm)
{
    if (alarm_take_bool(field, &alarm->used) != ESP_OK)
    {
        return 0U;
    }
    return IOT_ALARM_FIELD_USED;
}

/* 按 PIID 解析一个组合字段，返回它在完整性位图中的位置；0 表示字段非法。 */
static uint32_t alarm_parse_field(const xiot_prop_info_t *info, const xiot_prop_val_t *field,
                                  iot_alarm_slot_t *alarm)
{
    switch (info->piid)
    {
    case AC_PIID_ALARM_CRON:
        return alarm_parse_cron(field, alarm);
    case AC_PIID_ALARM_TEXT:
        return alarm_parse_text(field, alarm);
    case AC_PIID_ALARM_ENABLE:
        return alarm_parse_enable(field, alarm);
    case AC_PIID_ALARM_PLAY_MODE:
        return alarm_parse_play_mode(field, alarm);
    case AC_PIID_ALARM_TIME_MODE:
        return alarm_parse_time_mode(field, alarm);
    case AC_PIID_ALARM_USED:
        return alarm_parse_used(field, alarm);
    default:
        /* 未定义字段会破坏完整组合语义，必须拒绝。 */
        return 0U;
    }
}

/* 六个字段齐全且槽位整体合法才算通过。 */
static bool alarm_combination_is_complete(uint32_t seen, const iot_alarm_slot_t *alarm)
{
    if (seen != ((1U << ALARM_COMBINATION_NUM) - 1U))
    {
        return false;
    }
    return alarm_slot_is_valid(alarm);
}

/**
 * @brief 严格解析完整的闹钟组合值。
 * @param[in] value 输入组合值。
 * @param[out] alarm 接收完全校验后的候选槽位。
 * @return 成功返回 ESP_OK；字段、类型、范围或表达式非法返回 ESP_ERR_INVALID_ARG。
 */
static esp_err_t alarm_combination_parse(const xiot_prop_val_t *value, iot_alarm_slot_t *alarm)
{
    uint32_t seen = 0U; /* 已解析字段位图，用于拒绝缺失与重复字段。 */

    /* 前置条件：输入、输出、组合类型和组合容器都要有效。 */
    if (!value || !alarm)
    {
        return ESP_ERR_INVALID_ARG;
    }
    if (value->type != XIOT_PROPERTY_TYPE_COMBINATION || !value->p)
    {
        return ESP_ERR_INVALID_ARG;
    }
    const xiot_props_t *props = value->p; /* 输入组合属性容器。 */
    if (props->prop_cnt != ALARM_COMBINATION_NUM || !props->infos || !props->vals)
    {
        return ESP_ERR_INVALID_ARG;
    }

    /* 第 1 步：逐字段按 PIID 解析，位图记录出现过的字段。 */
    memset(alarm, 0, sizeof(*alarm));
    for (int index = 0; index < props->prop_cnt; index++)
    {
        uint32_t field_bit = alarm_parse_field(&props->infos[index], &props->vals[index], alarm);
        /* 字段非法、PIID 未知或同一 PIID 重复出现都拒绝。 */
        if (field_bit == 0U || (seen & field_bit) != 0U)
        {
            return ESP_ERR_INVALID_ARG;
        }
        seen |= field_bit;
    }

    /* 第 2 步：六个字段齐全且槽位整体合法才算通过。 */
    if (!alarm_combination_is_complete(seen, alarm))
    {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

/* 建互斥锁、事件队列，并从 Flash 恢复闹钟表。 */
static esp_err_t alarm_runtime_create(void)
{
    s_alarm_lock = xSemaphoreCreateMutex();
    /* 互斥锁创建失败时无法保护唯一状态表。 */
    if (!s_alarm_lock)
    {
        return ESP_ERR_NO_MEM;
    }

    s_alarm_queue = xQueueCreate(IOT_ALARM_EVENT_QUEUE_LEN, sizeof(iot_alarm_event_t));
    /* 事件队列创建失败时释放互斥锁。 */
    if (!s_alarm_queue)
    {
        vSemaphoreDelete(s_alarm_lock);
        s_alarm_lock = NULL;
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = alarm_blob_load(); /* 从 Flash 读取闹钟表的结果。 */
    /* 默认表也无法写入 Flash 时撤回队列和锁。 */
    if (err != ESP_OK)
    {
        vQueueDelete(s_alarm_queue);
        vSemaphoreDelete(s_alarm_lock);
        s_alarm_queue = NULL;
        s_alarm_lock = NULL;
    }
    return err;
}

/* 初始化槽位编号并启动播放工作任务；失败时撤回已建的任务和同步资源。 */
static esp_err_t alarm_worker_start(void)
{
    /* 第 1 步：初始化稳定槽位编号；cron 任务要等墙钟有效后再建。 */
    for (uint32_t slot = 0; slot < IOT_ALARM_SLOT_COUNT; slot++)
    {
        s_slot_ids[slot] = (uint8_t)slot;
        s_cron_jobs[slot] = NULL;
    }
    s_alarm_time_ready = false;

    /* 第 2 步：启动播放工作任务。 */
    esp_err_t err = app_task_create(&s_alarm_worker_spec, NULL, &s_alarm_worker);
    /* 工作任务创建失败时销毁本模块任务和同步资源。 */
    if (err != ESP_OK)
    {
        alarm_schedule_destroy_all();
        vQueueDelete(s_alarm_queue);
        vSemaphoreDelete(s_alarm_lock);
        s_alarm_queue = NULL;
        s_alarm_lock = NULL;
    }
    return err;
}

/* 订阅 NTP 同步和近场唤醒事件；近场唤醒订阅失败时把 NTP 订阅撤掉。 */
static esp_err_t alarm_events_subscribe(void)
{
    esp_err_t err = app_event_subscribe(APP_EVT_NTP_SYNCED, alarm_on_ntp_synced, NULL);
    /* NTP 订阅失败时没有需要撤销的订阅。 */
    if (err != ESP_OK)
    {
        return err;
    }

    err = app_event_subscribe(APP_EVT_NEAR_WAKE_WIN, alarm_on_near_wake, NULL);
    /* 近场唤醒订阅失败时撤销 NTP 订阅。 */
    if (err != ESP_OK)
    {
        (void)app_event_unsubscribe(APP_EVT_NTP_SYNCED, alarm_on_ntp_synced, NULL);
    }
    return err;
}

/* 启动中途失败时撤回资源：停任务、删队列和锁，并清掉已启动标记。 */
static void alarm_start_rollback(void)
{
    s_alarm_started = false;
    vTaskDelete(s_alarm_worker);
    vQueueDelete(s_alarm_queue);
    vSemaphoreDelete(s_alarm_lock);
    s_alarm_worker = NULL;
    s_alarm_queue = NULL;
    s_alarm_lock = NULL;
}

/* 初始化时墙钟已经可用就立刻恢复调度，避免错过订阅前到达的同步事件。 */
static void alarm_catch_up_schedule(void)
{
    time_t now = time(NULL); /* 初始化时的墙上时间。 */

    if (now >= IOT_ALARM_WALL_CLOCK_READY_SEC)
    {
        alarm_on_ntp_synced(NULL, NULL);
    }
}

/**
 * @brief 初始化闹钟状态、cron 调度和专用工作任务。
 * @return 成功返回 ESP_OK；重复初始化、存储或资源错误返回对应错误。
 */
esp_err_t iot_alarm_init(void)
{
    /* 前置条件：模块已启动时拒绝重复初始化。 */
    if (s_alarm_started)
    {
        return ESP_ERR_INVALID_STATE;
    }

    s_last_triggered_slot = -1;

    /* 第 1 步：建锁、事件队列并从 Flash 恢复闹钟表。 */
    esp_err_t err = alarm_runtime_create(); /* 本次初始化的结果。 */
    if (err != ESP_OK)
    {
        return err;
    }

    /* 第 2 步：初始化槽位编号并启动播放工作任务。 */
    err = alarm_worker_start();
    if (err != ESP_OK)
    {
        return err;
    }

    /* 第 3 步：订阅事件；失败时撤回任务、队列和锁。 */
    s_alarm_started = true;
    err = alarm_events_subscribe();
    if (err != ESP_OK)
    {
        alarm_start_rollback();
        return err;
    }

    /* 第 4 步：墙钟已同步时立即恢复调度，然后打印就绪日志。 */
    alarm_catch_up_schedule();
    joyinside_log_info(TAG, "Alarm service ready (%u slots), wall_clock_ready=%d",
                       (unsigned)IOT_ALARM_SLOT_COUNT, (int)s_alarm_time_ready);
    return ESP_OK;
}

/**
 * @brief 填充指定槽位的属性读取结果。
 * @param[in] piid 外层闹钟属性标识。
 * @param[out] out 属性读取结果。
 * @return 无。
 */
void iot_alarm_prop_read_fill(uint32_t piid, xiot_prop_result_t *out)
{
    /* 输出指针为空时无法返回结果。 */
    if (!out)
    {
        return;
    }

    out->status = -1;
    out->description = "alarm unavailable";
    out->val.type = XIOT_PROPERTY_TYPE_UNKOWN;

    int slot = alarm_slot_for_piid(piid); /* 外层 PIID 对应的槽位索引。 */
    /* 模块未完成初始化或 PIID 越界时返回失败结果。 */
    if (!s_alarm_started || !s_alarm_lock || slot < 0)
    {
        return;
    }

    iot_alarm_slot_t snapshot; /* 锁内复制的单槽快照。 */
    xSemaphoreTake(s_alarm_lock, portMAX_DELAY);
    snapshot = s_alarm_blob.slots[slot];
    xSemaphoreGive(s_alarm_lock);

    /* 组合值构造失败时保留失败结果。 */
    if (alarm_combination_build(&snapshot, &out->val) != ESP_OK)
    {
        out->description = "alarm get failed";
        return;
    }

    out->status = 0;
    out->description = NULL;
}

/* 校验槽位并严格解析组合值；返回要填进结果的失败原因，NULL 表示可以继续。 */
static const char *alarm_write_prepare(uint32_t piid, const xiot_prop_val_t *val,
                                       alarm_write_ctx_t *ctx)
{
    /* 前置条件：模块未完成初始化时拒绝写入。 */
    if (!s_alarm_started || !s_alarm_lock)
    {
        return "alarm piid not support";
    }

    /* 前置条件：PIID 必须能映射到槽位。 */
    ctx->slot = alarm_slot_for_piid(piid);
    if (ctx->slot < 0)
    {
        return "alarm piid not support";
    }

    /* 前置条件：字段不完整、重复、类型或范围非法时拒绝写入。 */
    if (alarm_combination_parse(val, &ctx->parsed) != ESP_OK)
    {
        return "alarm value invalid";
    }
    return NULL;
}

/* 时间已同步且槽位启用时先建好替代 cron 任务；建不起来就返回 false。 */
static bool alarm_replace_prepare_locked(alarm_write_ctx_t *ctx)
{
    if (!s_alarm_time_ready || ctx->parsed.enable == 0U)
    {
        return true;
    }

    ctx->replacement = alarm_cron_job_create((uint32_t)ctx->slot, ctx->parsed.cron);
    return ctx->replacement != NULL;
}

/* 写 Flash；成功后一次性替换内存表和 cron 任务，失败时保持原状。 */
static esp_err_t alarm_write_publish_locked(alarm_write_ctx_t *ctx)
{
    memcpy(ctx->candidate, &s_alarm_blob, sizeof(*ctx->candidate));
    ctx->candidate->slots[ctx->slot] = ctx->parsed;

    esp_err_t err = alarm_blob_write_flash(ctx->candidate); /* 候选表写入 Flash 的结果。 */
    if (err != ESP_OK)
    {
        return err;
    }

    cron_job *previous = s_cron_jobs[ctx->slot]; /* 写入成功后待淘汰的旧 cron 任务。 */
    memcpy(&s_alarm_blob, ctx->candidate, sizeof(s_alarm_blob));
    s_cron_jobs[ctx->slot] = ctx->replacement;
    ctx->replacement = NULL;
    /* 云端已禁用最近触发槽位时清除待停止记录，避免后续按键重复处理。 */
    if (ctx->parsed.enable == 0U && s_last_triggered_slot == ctx->slot)
    {
        drv_us673_stop_prompt_loop();
        s_last_triggered_slot = -1;
    }
    if (previous)
    {
        (void)cron_job_destroy(previous);
    }
    return ESP_OK;
}

/* 持锁完成"准备替代任务 → 写 Flash → 替换内存表"，并把结果写回 out。 */
static void alarm_prop_write_locked(alarm_write_ctx_t *ctx, xiot_prop_result_t *out)
{
    xSemaphoreTake(s_alarm_lock, portMAX_DELAY);
    if (!alarm_replace_prepare_locked(ctx))
    {
        out->description = "alarm schedule failed";
    }
    else if (alarm_write_publish_locked(ctx) == ESP_OK)
    {
        out->status = 0;
        out->description = NULL;
    }
    else
    {
        out->description = "alarm Flash write failed";
    }
    xSemaphoreGive(s_alarm_lock);
}

/* 释放本次写入没用上的候选任务和候选表。 */
static void alarm_write_ctx_release(alarm_write_ctx_t *ctx)
{
    if (ctx->replacement)
    {
        (void)cron_job_destroy(ctx->replacement);
        ctx->replacement = NULL;
    }
    app_mem_free(ctx->candidate);
    ctx->candidate = NULL;
}

/**
 * @brief 严格校验并原子写入指定闹钟槽位。
 * @param[in] piid 外层闹钟属性标识。
 * @param[in] val 输入组合属性。
 * @param[out] out 属性写入结果。
 * @return 无。
 */
void iot_alarm_prop_write(uint32_t piid, const xiot_prop_val_t *val, xiot_prop_result_t *out)
{
    alarm_write_ctx_t ctx = { 0 }; /* 本次写入的槽位、解析结果和候选数据。 */

    /* 前置条件：结果指针为空时无法返回处理状态。 */
    if (!out)
    {
        return;
    }
    out->status = -1;
    out->description = "alarm write failed";

    /* 第 1 步：校验槽位并严格解析组合值，失败时带出对应的失败原因。 */
    const char *reason = alarm_write_prepare(piid, val, &ctx); /* NULL 表示可以继续写入。 */
    if (reason)
    {
        out->description = reason;
        return;
    }

    /* 第 2 步：分配待写入 Flash 的候选完整表。 */
    ctx.candidate = app_mem_alloc_psram(sizeof(*ctx.candidate));
    if (!ctx.candidate)
    {
        out->description = "alarm no memory";
        return;
    }

    /* 第 3 步：持锁写 Flash 并替换内存表。 */
    alarm_prop_write_locked(&ctx, out);

    /* 第 4 步：写入成功后把新状态回给云端，App 才能确认关闭和删除已生效。 */
    if (out->status == 0)
    {
        alarm_report_change((uint32_t)ctx.slot, &ctx.parsed);
    }

    /* 收尾：释放没被接手的候选任务和候选表。 */
    alarm_write_ctx_release(&ctx);
}

/* 持锁把最近触发槽位改成禁用并写 Flash，成功后再销毁它的 cron 任务。 */
static esp_err_t alarm_disable_last_locked(int slot, iot_alarm_slot_t *snapshot)
{
    iot_alarm_slot_t disabled = s_alarm_blob.slots[slot]; /* enable=false 的候选槽位。 */
    disabled.enable = 0U;

    esp_err_t err = alarm_slot_write_flash_locked((uint32_t)slot, &disabled); /* 禁用写入结果。 */
    if (err != ESP_OK)
    {
        return err;
    }

    alarm_schedule_destroy_locked((uint32_t)slot);
    s_last_triggered_slot = -1;
    *snapshot = s_alarm_blob.slots[slot];
    return ESP_OK;
}

/**
 * @brief 禁用最近触发的闹钟，阻止其后续周期继续触发。
 * @return ESP_OK表示闹钟已写入 Flash 并禁用；ESP_ERR_INVALID_STATE表示尚无已触发闹钟；
 *         其他值表示资源不足或写入 Flash 失败。
 * @note 当前正在播放的这一遍铃声或TTS不会被打断，但铃声不再继续循环。
 * @note 必须在任务上下文调用；按键中断应先投递事件，不得在ISR中直接调用。
 */
esp_err_t iot_service_stop_alarm(void)
{
    iot_alarm_slot_t snapshot = { 0 }; /* 成功禁用后用于上报的槽位快照。 */
    int slot;                          /* 本次停止针对的最近触发槽位。 */

    /* 前置条件：闹钟模块尚未启动时没有可停止的有效槽位。 */
    if (!s_alarm_started || !s_alarm_lock)
    {
        return ESP_ERR_INVALID_STATE;
    }

    /* 第 1 步：持锁禁用最近触发的槽位并写 Flash。 */
    xSemaphoreTake(s_alarm_lock, portMAX_DELAY);
    slot = s_last_triggered_slot;
    /* 前置条件：尚无已触发槽位时直接返回，普通唤醒不申请候选表内存。 */
    if (slot < 0 || slot >= (int)IOT_ALARM_SLOT_COUNT)
    {
        xSemaphoreGive(s_alarm_lock);
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = alarm_disable_last_locked(slot, &snapshot); /* 禁用并写 Flash 的结果。 */
    xSemaphoreGive(s_alarm_lock);

    /* 唤醒后立即停止铃声循环，当前这一遍播完即止。 */
    drv_us673_stop_prompt_loop();

    /* 写入 Flash 失败时保持原配置和原 cron 任务，允许调用方重试。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Stop alarm Flash write failed: slot=%d", slot);
        return err;
    }

    /* 第 2 步：把禁用后的状态上报云端，再打日志。 */
    alarm_report_change((uint32_t)slot, &snapshot);
    joyinside_log_info(TAG, "Alarm disabled by local stop: slot=%d", slot);
    return ESP_OK;
}

/* 分配通知用的快照和两个数组；任一失败都释放已分配的并返回 false。 */
static bool alarm_notify_alloc(alarm_notify_ctx_t *ctx)
{
    ctx->snapshot = app_mem_alloc_psram(sizeof(*ctx->snapshot));
    ctx->infos = app_mem_calloc_psram(IOT_ALARM_SLOT_COUNT, sizeof(*ctx->infos));
    ctx->values = app_mem_calloc_psram(IOT_ALARM_SLOT_COUNT, sizeof(*ctx->values));

    /* 任一通知缓冲区分配失败时释放全部已分配内存。 */
    if (!ctx->snapshot || !ctx->infos || !ctx->values)
    {
        app_mem_free(ctx->snapshot);
        app_mem_free(ctx->infos);
        app_mem_free(ctx->values);
        return false;
    }
    return true;
}

/* 锁内复制完整闹钟表，再读设备 DID；读不到 DID 返回 false。 */
static bool alarm_notify_snapshot(alarm_notify_ctx_t *ctx)
{
    xSemaphoreTake(s_alarm_lock, portMAX_DELAY);
    memcpy(ctx->snapshot, &s_alarm_blob, sizeof(*ctx->snapshot));
    xSemaphoreGive(s_alarm_lock);

    return dev_info_get(KV_DEV_DID, ctx->did, sizeof(ctx->did)) == ESP_OK;
}

/* 逐槽构造组合值，构造成功的数量记在 ctx 里；任一槽位失败就停止。 */
static void alarm_notify_fill(alarm_notify_ctx_t *ctx)
{
    for (uint32_t slot = 0; slot < IOT_ALARM_SLOT_COUNT; slot++)
    {
        ctx->infos[slot].did = ctx->did;
        ctx->infos[slot].siid = AC_SRV_ALARM;
        ctx->infos[slot].piid = (uint16_t)(AC_PIID_ALARM_1 + slot);
        /* 任一槽位构造失败时终止构造，禁止发送部分通知。 */
        if (alarm_combination_build(&ctx->snapshot->slots[slot], &ctx->values[slot]) != ESP_OK)
        {
            return;
        }
        ctx->built_count++;
    }
}

/* 按固定槽位数量分批发送已构造的组合值；某批失败就停止。 */
static void alarm_notify_send(void *client, alarm_notify_ctx_t *ctx)
{
    for (uint32_t offset = 0; offset < ctx->built_count; offset += IOT_ALARM_NOTIFY_BATCH_LEN)
    {
        uint32_t remaining = ctx->built_count - offset; /* 从当前起点算起还没发的槽位数量。 */
        uint32_t batch_count = remaining < IOT_ALARM_NOTIFY_BATCH_LEN
                                   ? remaining
                                   : IOT_ALARM_NOTIFY_BATCH_LEN; /* 本批实际发送的槽位数量。 */
        /* 当前批次发送失败时停止后续上报，避免断链后继续刷包。 */
        if (iot_property_notify_batch(client, &ctx->infos[offset], &ctx->values[offset],
                                      (int)batch_count) != ESP_OK)
        {
            break;
        }
    }
}

/* 释放已构造的组合值和三个通知缓冲区。 */
static void alarm_notify_close(alarm_notify_ctx_t *ctx)
{
    for (uint32_t slot = 0; slot < ctx->built_count; slot++)
    {
        iot_alarm_combination_release(&ctx->values[slot]);
    }
    app_mem_free(ctx->snapshot);
    app_mem_free(ctx->infos);
    app_mem_free(ctx->values);
}

/**
 * @brief 向指定客户端通知全部闹钟槽位。
 * @param[in] client xcp_client 客户端句柄。
 * @return 无。
 */
void iot_alarm_notify(void *client)
{
    alarm_notify_ctx_t ctx = { 0 }; /* 本次全量通知的缓冲区、快照和设备标识。 */

    /* 前置条件：客户端为空或模块未完成初始化时无法通知。 */
    if (!client || !s_alarm_started || !s_alarm_lock)
    {
        return;
    }

    /* 第 1 步：分配通知用的快照和两个数组。 */
    if (!alarm_notify_alloc(&ctx))
    {
        return;
    }

    /* 第 2 步：锁内复制闹钟表并读 DID；读不到就整体放弃。 */
    if (alarm_notify_snapshot(&ctx))
    {
        /* 第 3 步：24 个槽位全部构造成功才分批发送。 */
        alarm_notify_fill(&ctx);
        if (ctx.built_count == IOT_ALARM_SLOT_COUNT)
        {
            alarm_notify_send(client, &ctx);
        }
    }

    /* 收尾：释放已构造的组合值和三个缓冲区。 */
    alarm_notify_close(&ctx);
}
