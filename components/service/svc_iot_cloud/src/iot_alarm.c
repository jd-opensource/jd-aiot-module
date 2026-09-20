#include "iot_alarm.h"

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

#define IOT_ALARM_BLOB_MAGIC        0x414C524DU          /* 持久化格式标识“ALRM”。 */
#define IOT_ALARM_BLOB_VERSION      1U                  /* 当前持久化格式版本。 */
#define IOT_ALARM_EVENT_QUEUE_LEN   IOT_ALARM_SLOT_COUNT /* 最多暂存每槽一次触发。 */
#define IOT_ALARM_NOTIFY_BATCH_LEN  4U                  /* 每包最多四槽，限制最坏报文长度。 */
#define IOT_ALARM_DID_MAX           64U                 /* 设备 DID 缓冲区容量。 */
#define IOT_ALARM_LEGACY_CRON_SIZE  32U                 /* v1.7.x闹钟文件中的固定cron字段长度。 */
#define IOT_ALARM_PROMPT            "alarm.mp3"         /* voice分区中的专用系统铃声。 */

/**
 * @brief 闹钟播放模式。
 */
typedef enum
{
    IOT_ALARM_PLAY_SYSTEM = 0, /* 播放本地系统铃声。 */
    IOT_ALARM_PLAY_VOICE  = 1, /* 通过 AI 云播报提醒文本。 */
} iot_alarm_play_mode_t;

/**
 * @brief 闹钟时间模式；v1 仅持久化，实际调度以 cron 为准。
 */
typedef enum
{
    IOT_ALARM_TIME_FIXED    = 1, /* 固定时间模式。 */
    IOT_ALARM_TIME_INTERVAL = 2, /* 间隔时间模式。 */
} iot_alarm_time_mode_t;

/**
 * @brief 单个槽位的稳定持久化布局。
 */
typedef struct
{
    char    cron[IOT_ALARM_CRON_MAX_LEN + 1U]; /* NUL 结尾的 cron 表达式。 */
    char    text[IOT_ALARM_TEXT_MAX_LEN + 1U]; /* NUL 结尾的提醒文本。 */
    uint8_t enable;                            /* 1 表示参与 cron 调度。 */
    uint8_t play_mode;                         /* iot_alarm_play_mode_t。 */
    uint8_t time_mode;                         /* iot_alarm_time_mode_t。 */
    uint8_t used;                              /* 1 表示该槽位至少触发过一次。 */
} iot_alarm_slot_t;

/**
 * @brief 带格式标识的完整闹钟持久化数据。
 */
typedef struct
{
    uint32_t         magic;                    /* 持久化格式魔数。 */
    uint16_t         version;                  /* 持久化格式版本。 */
    uint16_t         slot_count;               /* 写入时的槽位数量。 */
    iot_alarm_slot_t slots[IOT_ALARM_SLOT_COUNT]; /* 固定 24 槽闹钟表。 */
} iot_alarm_blob_t;

/**
 * @brief cron 回调投递给工作任务的轻量事件。
 */
typedef struct
{
    uint8_t slot;   /* 触发的槽位索引。 */
    int     job_id; /* cron 任务标识，用于丢弃配置替换前的旧事件。 */
} iot_alarm_event_t;

static const char *TAG = "iot_alarm"; /* 日志模块标签。 */

static EXT_RAM_BSS_ATTR iot_alarm_blob_t s_alarm_blob;        /* 闹钟状态与持久化唯一真值源，常驻PSRAM。 */
static cron_job         *s_cron_jobs[IOT_ALARM_SLOT_COUNT];    /* 各槽当前生效的 cron 任务。 */
static uint8_t           s_slot_ids[IOT_ALARM_SLOT_COUNT];     /* cron 回调使用的稳定槽位编号。 */
static SemaphoreHandle_t s_alarm_lock;                         /* 保护状态表、任务句柄及持久化事务。 */
static QueueHandle_t     s_alarm_queue;                        /* cron 到播放工作任务的事件队列。 */
static TaskHandle_t      s_alarm_worker;                       /* 专用播放与状态上报任务句柄。 */
static bool              s_alarm_started;                      /* 模块是否完成初始化。 */
static bool              s_alarm_time_ready;                   /* 系统时间同步后才允许创建cron任务。 */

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
 * @param[out] blob 待初始化的完整持久化数据。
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
 * @brief 使用 esp_cron 解析器校验表达式，不注册调度任务。
 * @param[in] expression 待校验的 cron 表达式。
 * @return 表达式合法返回 true，否则返回 false。
 */
static bool alarm_cron_is_valid(const char *expression)
{
    /* 空表达式不能创建启用的 cron 任务。 */
    if (!expression || expression[0] == '\0')
    {
        return false;
    }

    cron_job probe; /* 仅用于调用公开解析接口的临时任务对象。 */
    memset(&probe, 0, sizeof(probe));
    return cron_job_load_expression(&probe, expression) == 0;
}

/**
 * @brief 校验一个持久化槽位的范围和字符串边界。
 * @param[in] slot 待校验槽位。
 * @return 完整合法返回 true，否则返回 false。
 */
static bool alarm_slot_is_valid(const iot_alarm_slot_t *slot)
{
    /* 槽位为空时无法校验。 */
    if (!slot)
    {
        return false;
    }
    /* cron 或提醒文本缺少 NUL 时拒绝越界数据。 */
    if (!alarm_string_is_terminated(slot->cron, sizeof(slot->cron)) ||
        !alarm_string_is_terminated(slot->text, sizeof(slot->text)))
    {
        return false;
    }
    /* 布尔持久化字段只能为 0 或 1。 */
    if (slot->enable > 1U || slot->used > 1U)
    {
        return false;
    }
    /* 播放模式只能为系统铃声或语音提醒。 */
    if (slot->play_mode != IOT_ALARM_PLAY_SYSTEM && slot->play_mode != IOT_ALARM_PLAY_VOICE)
    {
        return false;
    }
    /* 时间模式只能为固定或间隔。 */
    if (slot->time_mode != IOT_ALARM_TIME_FIXED && slot->time_mode != IOT_ALARM_TIME_INTERVAL)
    {
        return false;
    }
    /* 语音提醒必须包含非空文本，避免触发后无法执行播报。 */
    if (slot->play_mode == IOT_ALARM_PLAY_VOICE && slot->text[0] == '\0')
    {
        return false;
    }
    /* 非空cron必须可解析，启用槽位不得使用空cron。 */
    if ((slot->cron[0] != '\0' && !alarm_cron_is_valid(slot->cron)) ||
        (slot->enable != 0U && slot->cron[0] == '\0'))
    {
        return false;
    }

    return true;
}

/**
 * @brief 校验完整持久化数据。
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

    /* slot 遍历并校验每个持久化槽位。 */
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
 * @brief 保存一份完整闹钟表。
 * @param[in] blob 待持久化数据。
 * @return 成功返回 ESP_OK，否则返回存储错误。
 */
static esp_err_t alarm_blob_persist(const iot_alarm_blob_t *blob)
{
    /* 持久化数据为空时拒绝写入。 */
    if (!blob)
    {
        return ESP_ERR_INVALID_ARG;
    }

    return dev_info_set(KV_ALARM_CONFIG, blob, sizeof(*blob));
}

/**
 * @brief 从v1.7.x单槽文件读取并转换一条闹钟配置。
 * @param[in] slot 槽位索引。
 * @param[out] alarm 接收转换后的槽位。
 * @return true表示旧文件完整且内容合法；false表示文件缺失或无效。
 */
static bool alarm_legacy_slot_load(uint32_t slot, iot_alarm_slot_t *alarm)
{
    /* 槽位或输出参数无效时拒绝迁移。 */
    if (slot >= IOT_ALARM_SLOT_COUNT || !alarm)
    {
        return false;
    }

    char path[32] =
    {
        0
    }; /* v1.7.x单槽闹钟文件路径。 */
    (void)snprintf(path, sizeof(path), "/v/a/alarm_%u.job", (unsigned)slot);
    FILE *file = fopen(path, "rb"); /* 待读取的旧版闹钟文件。 */
    /* 文件不存在时该槽无需迁移。 */
    if (!file)
    {
        return false;
    }

    char legacy_cron[IOT_ALARM_LEGACY_CRON_SIZE] =
    {
        0
    }; /* 旧版固定长度cron字段。 */
    bool enable = false; /* 旧版独立使能字段。 */
    bool used = false; /* 旧版触发标记。 */
    int play_mode = 0; /* 旧版四字节播放模式枚举。 */
    int time_mode = 0; /* 旧版四字节时间模式枚举。 */
    int text_len = 0; /* 旧版提醒文本字节数。 */
    bool valid = fread(legacy_cron, sizeof(legacy_cron), 1, file) == 1 &&
                 fread(&enable, sizeof(enable), 1, file) == 1 &&
                 fread(&used, sizeof(used), 1, file) == 1 &&
                 fread(&play_mode, sizeof(play_mode), 1, file) == 1 &&
                 fread(&time_mode, sizeof(time_mode), 1, file) == 1 &&
                 fread(&text_len, sizeof(text_len), 1, file) == 1; /* 固定头是否完整。 */
    /* 固定头完整且文本长度在新格式范围内时读取文本。 */
    if (valid && text_len >= 0 && text_len <= (int)IOT_ALARM_TEXT_MAX_LEN)
    {
        memset(alarm, 0, sizeof(*alarm));
        memcpy(alarm->cron, legacy_cron, sizeof(legacy_cron));
        alarm->cron[sizeof(legacy_cron)] = '\0';
        alarm->enable = enable ? 1U : 0U;
        alarm->used = used ? 1U : 0U;
        alarm->play_mode = (uint8_t)play_mode;
        alarm->time_mode = (uint8_t)time_mode;
        /* 非空提醒文本必须完整读取。 */
        if (text_len > 0 && fread(alarm->text, (size_t)text_len, 1, file) != 1)
        {
            valid = false;
        }
        alarm->text[text_len] = '\0';
    }
    /* 文本长度越界时拒绝读取正文。 */
    else
    {
        valid = false;
    }
    fclose(file);

    /* 转换后的全部字段必须满足新模块约束。 */
    if (!valid || !alarm_slot_is_valid(alarm))
    {
        return false;
    }
    return true;
}

/**
 * @brief 从v1.7.x文件迁移存在的闹钟槽位。
 * @param[out] blob 接收默认值和成功迁移的槽位。
 * @return true表示至少迁移一条合法旧闹钟；false表示无旧数据。
 */
static bool alarm_legacy_migrate(iot_alarm_blob_t *blob)
{
    alarm_blob_set_defaults(blob);
    bool migrated = false; /* 是否找到至少一条合法旧闹钟。 */
    /* slot逐一尝试读取旧版独立文件，缺失或损坏槽位保留默认值。 */
    for (uint32_t slot = 0; slot < IOT_ALARM_SLOT_COUNT; slot++)
    {
        iot_alarm_slot_t converted; /* 当前旧文件转换后的候选槽位。 */
        /* 旧文件完整合法时写入新表。 */
        if (alarm_legacy_slot_load(slot, &converted))
        {
            blob->slots[slot] = converted;
            migrated = true;
        }
    }
    return migrated;
}

/**
 * @brief 删除全部v1.7.x单槽闹钟文件，防止NVS清空后再次迁移。
 * @return 无。
 */
static void alarm_legacy_remove_all(void)
{
    /* slot逐一删除旧版文件；文件不存在时remove失败可安全忽略。 */
    for (uint32_t slot = 0; slot < IOT_ALARM_SLOT_COUNT; slot++)
    {
        char path[32] =
        {
            0
        }; /* 当前待删除的旧版闹钟文件路径。 */
        (void)snprintf(path, sizeof(path), "/v/a/alarm_%u.job", (unsigned)slot);
        (void)remove(path);
    }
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
    bool migrated = alarm_legacy_migrate(&s_alarm_blob); /* 是否从v1.7.x单槽文件恢复了旧闹钟。 */
    /* 找到旧闹钟时记录一次迁移结果。 */
    if (migrated)
    {
        joyinside_log_info(TAG, "Migrated legacy alarm files to versioned NVS blob");
    }
    /* 未找到旧闹钟时使用默认空表。 */
    else
    {
        joyinside_log_warn(TAG, "Alarm blob missing or invalid, reset defaults");
    }
    esp_err_t persist_err = alarm_blob_persist(&s_alarm_blob); /* 新格式闹钟表持久化结果。 */
    /* 迁移且持久化成功后删除旧文件，防止恢复出厂清空NVS后旧闹钟复活。 */
    if (migrated && persist_err == ESP_OK)
    {
        alarm_legacy_remove_all();
    }
    return persist_err;
}

/**
 * @brief cron 回调，仅投递槽位与任务身份，不执行播放或持久化。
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

    cron_job *job = cron_job_create(alarm->cron, alarm_cron_callback, &s_slot_ids[slot]); /* 新的槽位 cron 任务。 */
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

/**
 * @brief 构造一个槽位的 COMBINATION 属性值。
 * @param[in] alarm 槽位快照。
 * @param[out] out_val 接收组合值和动态内存。
 * @return 成功返回 ESP_OK；参数或内存错误返回对应错误。
 */
static esp_err_t alarm_combination_build(const iot_alarm_slot_t *alarm, xiot_prop_val_t *out_val)
{
    /* 输入槽位或输出值为空时拒绝构造。 */
    if (!alarm || !out_val)
    {
        return ESP_ERR_INVALID_ARG;
    }

    xiot_props_t *props = app_mem_calloc_psram(1, sizeof(*props)); /* 组合属性容器。 */
    /* 组合属性容器分配失败时返回内存错误。 */
    if (!props)
    {
        return ESP_ERR_NO_MEM;
    }

    props->infos = app_mem_calloc_psram(ALARM_COMBINATION_NUM, sizeof(*props->infos));
    props->vals = app_mem_calloc_psram(ALARM_COMBINATION_NUM, sizeof(*props->vals));
    /* 元信息和值数组任一分配失败时释放已分配内存。 */
    if (!props->infos || !props->vals)
    {
        app_mem_free(props->infos);
        app_mem_free(props->vals);
        app_mem_free(props);
        return ESP_ERR_NO_MEM;
    }

    char *cron = app_mem_strdup_psram(alarm->cron); /* 输出组合值持有的 cron 副本。 */
    char *text = app_mem_strdup_psram(alarm->text); /* 输出组合值持有的提醒文本副本。 */
    /* 任一字符串副本分配失败时释放完整组合容器。 */
    if (!cron || !text)
    {
        app_mem_free(cron);
        app_mem_free(text);
        app_mem_free(props->infos);
        app_mem_free(props->vals);
        app_mem_free(props);
        return ESP_ERR_NO_MEM;
    }

    props->prop_cnt = ALARM_COMBINATION_NUM;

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

    out_val->type = XIOT_PROPERTY_TYPE_COMBINATION;
    out_val->p = props;
    return ESP_OK;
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

    app_mem_free(props->infos);
    app_mem_free(props->vals);
    app_mem_free(props);
    val->p = NULL;
    val->type = XIOT_PROPERTY_TYPE_UNKOWN;
}

/**
 * @brief 上报单个闹钟槽位的最新状态。
 * @param[in] slot 槽位索引。
 * @param[in] alarm 已持久化的槽位快照。
 * @return 无。
 */
static void alarm_report_change(uint32_t slot, const iot_alarm_slot_t *alarm)
{
    /* 槽位越界或快照为空时拒绝上报。 */
    if (slot >= IOT_ALARM_SLOT_COUNT || !alarm)
    {
        return;
    }

    void *client = iot_cloud_get_client(); /* 当前 IoT 云客户端句柄。 */
    /* 客户端不存在或链路未连接时跳过本次上报。 */
    if (!client || !iot_cloud_is_connected())
    {
        return;
    }

    char did[IOT_ALARM_DID_MAX] =
    {
        0
    }; /* 设备 DID 缓冲区。 */
    /* DID 读取失败时无法构造合法属性标识。 */
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK)
    {
        return;
    }

    xiot_prop_val_t value =
    {
        0
    }; /* 待上报的组合属性值。 */
    /* 组合值构造失败时终止本次上报。 */
    if (alarm_combination_build(alarm, &value) != ESP_OK)
    {
        return;
    }

    xiot_prop_info_t info =
    {
        0
    }; /* 待上报属性标识。 */
    info.did = did;
    info.siid = AC_SRV_ALARM;
    info.piid = (uint16_t)(AC_PIID_ALARM_1 + slot);

    char packet_id[21] =
    {
        0
    }; /* 云端消息包标识。 */
    xcp_client_get_packet_id(client, packet_id);

    cJSON *message = xiot_property_change_message_create(packet_id, &info, &value, 1); /* 属性变更消息。 */
    /* JSON 消息创建成功时发送并释放。 */
    if (message)
    {
        xcp_client_send(client, message);
        cJSON_Delete(message);
    }

    iot_alarm_combination_release(&value);
}

/**
 * @brief 处理一次已验证的闹钟触发。
 * @param[in] event cron 回调投递的槽位事件。
 * @return 无。
 */
static void alarm_event_process(const iot_alarm_event_t *event)
{
    /* 事件为空或槽位越界时拒绝处理。 */
    if (!event || event->slot >= IOT_ALARM_SLOT_COUNT)
    {
        return;
    }

    iot_alarm_slot_t snapshot; /* 持久化成功后用于播放和上报的槽位快照。 */
    bool accepted = false;     /* 事件是否对应当前启用的 cron 任务。 */

    xSemaphoreTake(s_alarm_lock, portMAX_DELAY);
    cron_job *active_job = s_cron_jobs[event->slot]; /* 当前槽位生效的 cron 任务。 */
    /* 任务存在、身份匹配且槽位仍启用时接受该触发。 */
    if (active_job && active_job->id == event->job_id && s_alarm_blob.slots[event->slot].enable != 0U)
    {
        snapshot = s_alarm_blob.slots[event->slot];
        /* used已持久化的周期闹钟直接播放，避免每次触发重写整份NVS。 */
        if (snapshot.used != 0U)
        {
            accepted = true;
        }
        /* 首次触发需要先原子持久化used状态。 */
        else
        {
            iot_alarm_blob_t *candidate = app_mem_alloc_psram(sizeof(*candidate)); /* used更新的候选完整表。 */
            /* 候选表分配成功时执行完整表持久化事务。 */
            if (candidate)
            {
                memcpy(candidate, &s_alarm_blob, sizeof(*candidate));
                candidate->slots[event->slot].used = 1U;

                esp_err_t persist_err = alarm_blob_persist(candidate); /* used状态持久化结果。 */
                /* 仅在完整表持久化成功后替换内存状态。 */
                if (persist_err == ESP_OK)
                {
                    memcpy(&s_alarm_blob, candidate, sizeof(s_alarm_blob));
                    snapshot = s_alarm_blob.slots[event->slot];
                    accepted = true;
                }
                /* 持久化失败时仅更新运行态used，既有有效闹钟仍必须按时播放。 */
                else
                {
                    s_alarm_blob.slots[event->slot].used = 1U;
                    snapshot = s_alarm_blob.slots[event->slot];
                    accepted = true;
                    joyinside_log_err(TAG, "Persist trigger failed: slot=%u", (unsigned)event->slot);
                }
                app_mem_free(candidate);
            }
            /* 候选表内存不足时仅更新运行态used，避免因非关键标记丢失闹钟播放。 */
            else
            {
                s_alarm_blob.slots[event->slot].used = 1U;
                snapshot = s_alarm_blob.slots[event->slot];
                accepted = true;
                joyinside_log_err(TAG, "OOM persisting trigger: slot=%u", (unsigned)event->slot);
            }
        }
    }
    xSemaphoreGive(s_alarm_lock);

    /* 事件过期或 used 未成功持久化时不播放和不上报。 */
    if (!accepted)
    {
        return;
    }

    /* 系统铃声模式调用本地提示音队列。 */
    if (snapshot.play_mode == IOT_ALARM_PLAY_SYSTEM)
    {
        bool queued = drv_us673_play_prompt(IOT_ALARM_PROMPT); /* 专用铃声是否成功进入播放队列。 */
        /* 本地播放队列拒绝时记录失败。 */
        if (!queued)
        {
            joyinside_log_err(TAG, "System alarm playback failed: slot=%u", (unsigned)event->slot);
        }
    }
    /* 语音提醒模式调用AI云文本播报。 */
    else if (snapshot.play_mode == IOT_ALARM_PLAY_VOICE)
    {
        esp_err_t speak_err = ai_cloud_speak_text(snapshot.text); /* 云端文本播报请求结果。 */
        /* 云链路或请求失败时记录失败，避免静默假成功。 */
        if (speak_err != ESP_OK)
        {
            joyinside_log_err(TAG,
                               "Voice alarm playback failed: slot=%u err=%s",
                               (unsigned)event->slot,
                               esp_err_to_name(speak_err));
        }
    }

    alarm_report_change(event->slot, &snapshot);
}

/**
 * @brief 闹钟专用工作任务，串行执行持久化、播放和上报。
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

    /* 模块尚未完成初始化时忽略提前到达的时间事件。 */
    if (!s_alarm_started || !s_alarm_lock)
    {
        return;
    }

    xSemaphoreTake(s_alarm_lock, portMAX_DELAY);
    /* 调度器已启动时仅重算全部任务期限，适配后续校时。 */
    if (s_alarm_time_ready)
    {
        cron_job_reschedule_all();
        xSemaphoreGive(s_alarm_lock);
        return;
    }

    esp_err_t err = ESP_OK; /* 首次创建持久化闹钟任务的结果。 */
    /* slot遍历并在有效墙钟建立后恢复启用的cron任务。 */
    for (uint32_t slot = 0; slot < IOT_ALARM_SLOT_COUNT; slot++)
    {
        err = alarm_schedule_create_locked(slot, &s_alarm_blob.slots[slot]);
        /* 任一任务创建失败时停止继续恢复。 */
        if (err != ESP_OK)
        {
            break;
        }
    }

    /* 全部任务创建成功后启动全局调度器。 */
    if (err == ESP_OK)
    {
        /* 全局调度器启动成功时发布时间就绪状态。 */
        if (cron_start() == 0)
        {
            s_alarm_time_ready = true;
            joyinside_log_info(TAG, "Alarm scheduler started after NTP sync");
        }
        /* 全局调度器启动失败时转为统一失败清理。 */
        else
        {
            err = ESP_FAIL;
        }
    }
    /* 创建或启动失败时销毁本轮全部任务，等待后续NTP事件重试。 */
    if (err != ESP_OK)
    {
        /* slot遍历并清理首次恢复阶段可能创建的任务。 */
        for (uint32_t slot = 0; slot < IOT_ALARM_SLOT_COUNT; slot++)
        {
            alarm_schedule_destroy_locked(slot);
        }
        joyinside_log_warn(TAG, "Alarm scheduler start failed: %s", esp_err_to_name(err));
    }
    xSemaphoreGive(s_alarm_lock);
}

/**
 * @brief 严格解析完整的闹钟组合值。
 * @param[in] value 输入组合值。
 * @param[out] alarm 接收完全校验后的候选槽位。
 * @return 成功返回 ESP_OK；字段、类型、范围或表达式非法返回 ESP_ERR_INVALID_ARG。
 */
static esp_err_t alarm_combination_parse(const xiot_prop_val_t *value, iot_alarm_slot_t *alarm)
{
    /* 输入、输出、组合类型或组合容器任一无效时拒绝解析。 */
    if (!value || !alarm || value->type != XIOT_PROPERTY_TYPE_COMBINATION || !value->p)
    {
        return ESP_ERR_INVALID_ARG;
    }

    const xiot_props_t *props = value->p; /* 输入组合属性容器。 */
    /* 必须恰好包含六个字段，且元信息和值数组均存在。 */
    if (props->prop_cnt != ALARM_COMBINATION_NUM || !props->infos || !props->vals)
    {
        return ESP_ERR_INVALID_ARG;
    }

    uint32_t seen = 0U; /* 已解析字段位图，用于拒绝缺失与重复字段。 */
    memset(alarm, 0, sizeof(*alarm));

    /* index 遍历六个输入字段并按 PIID 严格解析。 */
    for (int index = 0; index < props->prop_cnt; index++)
    {
        const uint16_t field_piid = props->infos[index].piid; /* 当前组合字段 PIID。 */
        const xiot_prop_val_t *field = &props->vals[index];   /* 当前组合字段值。 */
        uint32_t field_bit = 0U;                              /* 当前字段在完整性位图中的位置。 */

        /* cron 字段必须为有界字符串；仅禁用槽位允许空表达式。 */
        if (field_piid == AC_PIID_ALARM_CRON)
        {
            field_bit = 1U << 0;
            /* 类型、指针或长度任一不合法时拒绝输入。 */
            if (field->type != XIOT_PROPERTY_TYPE_STRING || !field->s)
            {
                return ESP_ERR_INVALID_ARG;
            }
            size_t length = strnlen(field->s, IOT_ALARM_CRON_MAX_LEN + 1U); /* cron 的有界字节长度。 */
            /* cron 超过明确上限时拒绝输入。 */
            if (length > IOT_ALARM_CRON_MAX_LEN)
            {
                return ESP_ERR_INVALID_ARG;
            }
            memcpy(alarm->cron, field->s, length + 1U);
        }
        /* 提醒文本必须为有界字符串，允许空文本。 */
        else if (field_piid == AC_PIID_ALARM_TEXT)
        {
            field_bit = 1U << 1;
            /* 类型或字符串指针不合法时拒绝输入。 */
            if (field->type != XIOT_PROPERTY_TYPE_STRING || !field->s)
            {
                return ESP_ERR_INVALID_ARG;
            }
            size_t length = strnlen(field->s, IOT_ALARM_TEXT_MAX_LEN + 1U); /* 提醒文本的有界字节长度。 */
            /* 提醒文本超过明确上限时拒绝输入。 */
            if (length > IOT_ALARM_TEXT_MAX_LEN)
            {
                return ESP_ERR_INVALID_ARG;
            }
            memcpy(alarm->text, field->s, length + 1U);
        }
        /* enable 字段必须为规范布尔值。 */
        else if (field_piid == AC_PIID_ALARM_ENABLE)
        {
            field_bit = 1U << 2;
            /* 类型不是 BOOL 或数值不在 0..1 时拒绝输入。 */
            if (field->type != XIOT_PROPERTY_TYPE_BOOL || field->u > 1U)
            {
                return ESP_ERR_INVALID_ARG;
            }
            alarm->enable = (uint8_t)field->u;
        }
        /* play_mode 经 JSON 解析后必须为 INT32，且范围为 0..1。 */
        else if (field_piid == AC_PIID_ALARM_PLAY_MODE)
        {
            field_bit = 1U << 3;
            /* 类型不是 INT32 或模式不在 0..1 时拒绝输入。 */
            if (field->type != XIOT_PROPERTY_TYPE_INT32 ||
                field->i < IOT_ALARM_PLAY_SYSTEM || field->i > IOT_ALARM_PLAY_VOICE)
            {
                return ESP_ERR_INVALID_ARG;
            }
            alarm->play_mode = (uint8_t)field->i;
        }
        /* time_mode 经 JSON 解析后必须为 INT32，且范围为 1..2。 */
        else if (field_piid == AC_PIID_ALARM_TIME_MODE)
        {
            field_bit = 1U << 4;
            /* 类型不是 INT32 或模式不在 1..2 时拒绝输入。 */
            if (field->type != XIOT_PROPERTY_TYPE_INT32 ||
                field->i < IOT_ALARM_TIME_FIXED || field->i > IOT_ALARM_TIME_INTERVAL)
            {
                return ESP_ERR_INVALID_ARG;
            }
            alarm->time_mode = (uint8_t)field->i;
        }
        /* used 字段必须为规范布尔值。 */
        else if (field_piid == AC_PIID_ALARM_USED)
        {
            field_bit = 1U << 5;
            /* 类型不是 BOOL 或数值不在 0..1 时拒绝输入。 */
            if (field->type != XIOT_PROPERTY_TYPE_BOOL || field->u > 1U)
            {
                return ESP_ERR_INVALID_ARG;
            }
            alarm->used = (uint8_t)field->u;
        }
        /* 未定义字段会破坏完整组合语义，必须拒绝。 */
        else
        {
            return ESP_ERR_INVALID_ARG;
        }

        /* 当前 PIID 已出现时拒绝重复字段。 */
        if ((seen & field_bit) != 0U)
        {
            return ESP_ERR_INVALID_ARG;
        }
        seen |= field_bit;
    }

    /* 六个字段未全部出现时拒绝输入。 */
    if (seen != ((1U << ALARM_COMBINATION_NUM) - 1U))
    {
        return ESP_ERR_INVALID_ARG;
    }
    /* cron 表达式或槽位范围未通过最终校验时拒绝输入。 */
    if (!alarm_slot_is_valid(alarm))
    {
        return ESP_ERR_INVALID_ARG;
    }

    return ESP_OK;
}

/**
 * @brief 初始化闹钟状态、cron 调度和专用工作任务。
 * @return 成功返回 ESP_OK；重复初始化、存储或资源错误返回对应错误。
 */
esp_err_t iot_alarm_init(void)
{
    /* 模块已启动时拒绝重复初始化。 */
    if (s_alarm_started)
    {
        return ESP_ERR_INVALID_STATE;
    }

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

    esp_err_t err = alarm_blob_load(); /* 闹钟持久化恢复结果。 */
    /* 默认表也无法持久化时终止初始化。 */
    if (err != ESP_OK)
    {
        vQueueDelete(s_alarm_queue);
        vSemaphoreDelete(s_alarm_lock);
        s_alarm_queue = NULL;
        s_alarm_lock = NULL;
        return err;
    }

    /* slot初始化稳定编号；cron任务必须等待NTP墙钟有效后再创建。 */
    for (uint32_t slot = 0; slot < IOT_ALARM_SLOT_COUNT; slot++)
    {
        s_slot_ids[slot] = (uint8_t)slot;
        s_cron_jobs[slot] = NULL;
    }
    s_alarm_time_ready = false;

    const app_task_spec_t worker_spec =
    {
        .name = "iot_alarm",
        .fn = alarm_worker_task,
        .stack_bytes = APP_TASK_STACK_TIMER_SCHED,
        .priority = APP_TASK_PRIO_TIMER_SCHED,
        .core_id = APP_TASK_CORE_ANY,
        .caps = MALLOC_CAP_SPIRAM,
    }; /* 闹钟播放工作任务创建规格。 */
    err = app_task_create(&worker_spec, NULL, &s_alarm_worker);
    /* 工作任务创建失败时销毁本模块任务和同步资源。 */
    if (err != ESP_OK)
    {
        /* slot 遍历并销毁所有闹钟 cron 任务。 */
        for (uint32_t slot = 0; slot < IOT_ALARM_SLOT_COUNT; slot++)
        {
            alarm_schedule_destroy_locked(slot);
        }
        vQueueDelete(s_alarm_queue);
        vSemaphoreDelete(s_alarm_lock);
        s_alarm_queue = NULL;
        s_alarm_lock = NULL;
        return err;
    }

    s_alarm_started = true;
    err = app_event_subscribe(APP_EVT_NTP_SYNCED, alarm_on_ntp_synced, NULL);
    /* NTP事件订阅失败时停止工作任务并释放本模块资源。 */
    if (err != ESP_OK)
    {
        s_alarm_started = false;
        vTaskDelete(s_alarm_worker);
        vQueueDelete(s_alarm_queue);
        vSemaphoreDelete(s_alarm_lock);
        s_alarm_worker = NULL;
        s_alarm_queue = NULL;
        s_alarm_lock = NULL;
        return err;
    }

    time_t now = time(NULL); /* 判断初始化时墙钟是否已经由此前流程同步。 */
    /* 墙钟已晚于2020年时立即恢复调度，避免错过早于订阅到达的同步事件。 */
    if (now >= 1577836800)
    {
        alarm_on_ntp_synced(NULL, NULL);
    }
    joyinside_log_info(TAG,
                       "Alarm service ready (%u slots), wall_clock_ready=%d",
                       (unsigned)IOT_ALARM_SLOT_COUNT,
                       (int)s_alarm_time_ready);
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

/**
 * @brief 严格校验并原子写入指定闹钟槽位。
 * @param[in] piid 外层闹钟属性标识。
 * @param[in] val 输入组合属性。
 * @param[out] out 属性写入结果。
 * @return 无。
 */
void iot_alarm_prop_write(uint32_t piid, const xiot_prop_val_t *val, xiot_prop_result_t *out)
{
    /* 结果指针为空时无法返回处理状态。 */
    if (!out)
    {
        return;
    }

    out->status = -1;
    out->description = "alarm write failed";

    int slot = alarm_slot_for_piid(piid); /* 外层 PIID 对应的槽位索引。 */
    /* 模块未完成初始化或 PIID 越界时拒绝写入。 */
    if (!s_alarm_started || !s_alarm_lock || slot < 0)
    {
        out->description = "alarm piid not support";
        return;
    }

    iot_alarm_slot_t parsed; /* 完整解析并校验后的候选槽位。 */
    /* 组合字段不完整、重复、类型或范围非法时拒绝写入。 */
    if (alarm_combination_parse(val, &parsed) != ESP_OK)
    {
        out->description = "alarm value invalid";
        return;
    }

    iot_alarm_blob_t *candidate = app_mem_alloc_psram(sizeof(*candidate)); /* 待持久化的候选完整表。 */
    /* 候选完整表分配失败时不改变任何状态。 */
    if (!candidate)
    {
        out->description = "alarm no memory";
        return;
    }

    xSemaphoreTake(s_alarm_lock, portMAX_DELAY);
    cron_job *replacement = NULL; /* 持久化成功后接管的替代cron任务。 */
    /* 时间已同步且配置启用时，必须先证明cron任务可成功分配和注册。 */
    if (s_alarm_time_ready && parsed.enable != 0U)
    {
        replacement = cron_job_create(parsed.cron, alarm_cron_callback, &s_slot_ids[slot]);
        /* 替代任务创建失败时解锁并保留旧持久状态和旧调度任务。 */
        if (!replacement)
        {
            xSemaphoreGive(s_alarm_lock);
            app_mem_free(candidate);
            out->description = "alarm schedule failed";
            return;
        }
    }

    memcpy(candidate, &s_alarm_blob, sizeof(*candidate));
    candidate->slots[slot] = parsed;

    esp_err_t persist_err = alarm_blob_persist(candidate); /* 候选完整表持久化结果。 */
    /* 仅在持久化成功后一次替换内存状态与调度任务所有权。 */
    if (persist_err == ESP_OK)
    {
        cron_job *previous = s_cron_jobs[slot]; /* 持久化成功后待淘汰的旧 cron 任务。 */
        memcpy(&s_alarm_blob, candidate, sizeof(s_alarm_blob));
        s_cron_jobs[slot] = replacement;
        replacement = NULL;

        /* 旧任务存在时在替代任务发布后将其销毁。 */
        if (previous)
        {
            (void)cron_job_destroy(previous);
        }
        out->status = 0;
        out->description = NULL;
    }
    /* 持久化失败时保持内存状态和旧 cron 任务不变。 */
    else
    {
        out->description = "alarm persist failed";
    }
    xSemaphoreGive(s_alarm_lock);

    /* 持久化失败时销毁尚未接管的候选 cron 任务。 */
    if (replacement)
    {
        (void)cron_job_destroy(replacement);
    }
    app_mem_free(candidate);
}

/**
 * @brief 向指定客户端通知全部闹钟槽位。
 * @param[in] client xcp_client 客户端句柄。
 * @return 无。
 */
void iot_alarm_notify(void *client)
{
    /* 客户端为空或模块未完成初始化时无法通知。 */
    if (!client || !s_alarm_started || !s_alarm_lock)
    {
        return;
    }

    iot_alarm_blob_t *snapshot = app_mem_alloc_psram(sizeof(*snapshot)); /* 锁内复制的完整闹钟快照。 */
    xiot_prop_info_t *infos = app_mem_calloc_psram(IOT_ALARM_SLOT_COUNT, sizeof(*infos)); /* 通知属性标识数组。 */
    xiot_prop_val_t *values = app_mem_calloc_psram(IOT_ALARM_SLOT_COUNT, sizeof(*values)); /* 通知组合值数组。 */
    /* 任一通知缓冲区分配失败时释放全部已分配内存。 */
    if (!snapshot || !infos || !values)
    {
        app_mem_free(snapshot);
        app_mem_free(infos);
        app_mem_free(values);
        return;
    }

    xSemaphoreTake(s_alarm_lock, portMAX_DELAY);
    memcpy(snapshot, &s_alarm_blob, sizeof(*snapshot));
    xSemaphoreGive(s_alarm_lock);

    char did[IOT_ALARM_DID_MAX] =
    {
        0
    }; /* 设备 DID 缓冲区。 */
    /* DID 读取失败时无法构造合法通知。 */
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK)
    {
        app_mem_free(snapshot);
        app_mem_free(infos);
        app_mem_free(values);
        return;
    }

    uint32_t built_count = 0U; /* 已成功构造、需要释放的组合值数量。 */
    esp_err_t build_err = ESP_OK; /* 批量组合值构造结果。 */
    /* slot 遍历并构造全部 24 个通知属性。 */
    for (uint32_t slot = 0; slot < IOT_ALARM_SLOT_COUNT; slot++)
    {
        infos[slot].did = did;
        infos[slot].siid = AC_SRV_ALARM;
        infos[slot].piid = (uint16_t)(AC_PIID_ALARM_1 + slot);
        build_err = alarm_combination_build(&snapshot->slots[slot], &values[slot]);
        /* 任一槽位构造失败时终止构造，禁止发送部分通知。 */
        if (build_err != ESP_OK)
        {
            break;
        }
        built_count++;
    }

    /* 全部组合值成功构造时按固定槽位数量分批发送。 */
    if (build_err == ESP_OK)
    {
        /* offset 表示当前通知批次在闹钟数组中的起始下标。 */
        for (uint32_t offset = 0; offset < built_count; offset += IOT_ALARM_NOTIFY_BATCH_LEN)
        {
            uint32_t remaining = built_count - offset; /* 从当前起点算起仍待发送的槽位数量。 */
            uint32_t batch_count = remaining < IOT_ALARM_NOTIFY_BATCH_LEN
                                       ? remaining
                                       : IOT_ALARM_NOTIFY_BATCH_LEN; /* 当前通知实际包含的槽位数量。 */
            /* 当前批次发送失败时停止后续上报，避免断链后继续刷包。 */
            if (iot_property_notify_batch(client, &infos[offset], &values[offset], (int)batch_count) != ESP_OK)
            {
                break;
            }
        }
    }

    /* slot 遍历并释放已构造的组合值。 */
    for (uint32_t slot = 0; slot < built_count; slot++)
    {
        iot_alarm_combination_release(&values[slot]);
    }
    app_mem_free(snapshot);
    app_mem_free(infos);
    app_mem_free(values);
}
