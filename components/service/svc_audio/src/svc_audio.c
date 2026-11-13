#include "svc_audio.h"

#include <stdint.h>
#include <string.h>

#include "app_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "joyinside_log.h"

#include "drv_us673.h"
#include "svc_dev_info.h"

/* ============================= svc_audio 框架卡 =============================
 * 职责：音频策略的唯一所有者——把上层设置写成 US673 控制帧和 Flash 记录，把 US673 回调转成事件
 *
 *   来源（入口 3）           关键链路（本模块）                              去向（出口 3）
 * ① 服务框架 ──► init ─► settings_init ─► drv_us673_init ─► 启动音频状态 ──► 控制帧
 * ② US673 回调 ─┬─► on_us673_wake ──────────────► APP_EVT_WAKEUP ──────────► 事件总线
 *               ├─► on_us673_offline_keyword ───► APP_EVT_OFFLINE_KEYWORD ─► 事件总线
 *               ├─► on_us673_offline_asr_timeout ► APP_EVT_OFFLINE_ASR_TIMEOUT ► 事件总线
 *               ├─► on_us673_reply_finished ────► APP_EVT_AI_REPLY_FINISHED ► 事件总线
 *               ├─► on_us673_restarted ─────────► APP_EVT_US673_RESTARTED ──► 事件总线
 *               ├─► on_audio_enabled ───────────► 驱动查询麦克风是否允许
 *               └─► on_multi_dialogue ──────────► 驱动查询是否多轮对话
 * ③ 对外 API ─[写锁且服务就绪]─► 下发 US673 ─► 写 Flash ─► 提交策略 ─► 事件总线
 *
 * [前置条件] 音频服务已就绪并持有 s_settings_mutex；未就绪的写请求直接返回 ESP_ERR_INVALID_STATE
 * 时序：设置 API → 加锁 → 下发 US673 → 写入 Flash → 成功才提交 s_settings → 解锁 → 上报事件
 * 文件职责：svc_audio.c 音频策略与 US673 回调接入 | svc_audio.h 音量曲线类型与对外 API
 * ========================================================================== */

/* 服务描述符要引用文件末尾的入口函数，先在这里声明。 */
static esp_err_t svc_audio_init(void *ctx);
static esp_err_t svc_audio_start(void *ctx);
static esp_err_t svc_audio_deinit(void *ctx);

/* US673 回调，排列顺序与 k_us673_config 表项一致。 */
static void on_us673_wake(void *ctx);
static void on_us673_offline_keyword(const uint8_t *data, uint16_t len, void *ctx);
static void on_us673_offline_asr_timeout(void *ctx);
static void on_us673_reply_finished(void *ctx);
static void on_us673_restarted(void *ctx);
static bool on_audio_enabled(void *ctx);
static bool on_multi_dialogue(void *ctx);

/* US673 回调目录：驱动通过本表拿到音频策略；未列出的回调保持 NULL。 */
static const drv_us673_config_t k_us673_config =
{
    .on_wake                = on_us673_wake,                /* 唤醒词上报 */
    .on_offline_keyword     = on_us673_offline_keyword,     /* 离线命令词文本 */
    .on_offline_asr_timeout = on_us673_offline_asr_timeout, /* 离线识别窗口结束 */
    .on_reply_finished      = on_us673_reply_finished,      /* 云端回复播放完成 */
    .on_restarted           = on_us673_restarted,           /* US673 意外重启 */
    .audio_enabled          = on_audio_enabled,             /* 麦克风与唤醒是否允许 */
    .multi_dialogue         = on_multi_dialogue,            /* 是否多轮对话 */
};

/* 音频服务描述；init/start/deinit 在文件末尾。 */
static const app_service_t s_service =
{
    .name   = "svc_audio",
    .init   = svc_audio_init,
    .start  = svc_audio_start,
    .stop   = NULL,
    .deinit = svc_audio_deinit,
    .ctx    = NULL,
};

/* 开局下发给 US673 的默认增益。 */
#define SVC_AUDIO_DEFAULT_MIC_GAIN                          10
#define SVC_AUDIO_DEFAULT_AEC_GAIN                          10

/* 音量曲线 dB 值允许范围，单位 dB×100；超出范围视为 Flash 里的坏记录。 */
#define SVC_AUDIO_CURVE_DB_MIN                              (-12000)
#define SVC_AUDIO_CURVE_DB_MAX                              0
/* 对数曲线强度系数上限，防止异常记录把整条曲线算成静音。 */
#define SVC_AUDIO_CURVE_K_MAX                               10000

/* 音频服务日志标签。 */
static const char *TAG = "svc_audio";

/* 音频策略状态的唯一所有者。 */
static struct
{
    int volume;                                             /* 解除静音后恢复的目标音量 */
    bool audio_enabled;                                     /* 音频总使能目标状态 */
    bool mic_enabled;                                       /* 麦克风独立使能偏好 */
    bool speaker_enabled;                                   /* 扬声器独立使能偏好 */
    bool full_duplex;                                       /* 全双工多轮对话模式 */
    svc_audio_volume_curve_t volume_curve;                  /* 扬声器音量曲线：默认表、对数或自定义 */
    int8_t kws_wakeup_offset_01;                            /* 唤醒词灵敏度偏移，单位 0.1，叠加默认 -4 */
    int8_t kws_cmd_offset_01;                               /* 命令词灵敏度偏移，单位 0.1，叠加默认 -4 */
} s_settings;

/* 串行化音频策略读取、写入 Flash 与硬件应用。 */
static SemaphoreHandle_t s_settings_mutex;
/* 提供音频策略互斥量的静态存储。 */
static StaticSemaphore_t s_settings_mutex_storage;
/* 标记音频驱动与策略是否完成初始化并允许业务写入。 */
static bool s_service_ready;

/* 扬声器是否应当出声：总使能开启且扬声器偏好开启。 */
static bool is_speaker_output_enabled_locked(void)
{
    return s_settings.audio_enabled && s_settings.speaker_enabled;
}

/* 扬声器是否应当静音：总使能关闭或扬声器偏好关闭。 */
static bool is_speaker_muted_locked(void)
{
    return !is_speaker_output_enabled_locked();
}

/* 麦克风是否应当使能：总使能开启且麦克风偏好开启。 */
static bool is_mic_enabled_locked(void)
{
    return s_settings.audio_enabled && s_settings.mic_enabled;
}

/* 把请求音量限制到设备允许的 10%～100%。 */
static int normalize_volume(int64_t requested_volume)
{
    /* 请求值低于最低音量时返回最低音量。 */
    if (requested_volume < AUDIO_VOLUME_MIN)
    {
        return AUDIO_VOLUME_MIN;
    }

    /* 请求值超过设备上限时返回最高音量。 */
    if (requested_volume > AUDIO_VOLUME_MAX)
    {
        return AUDIO_VOLUME_MAX;
    }

    return (int)requested_volume;
}

/* 两路灵敏度偏移是否都落在 -100～100。 */
static bool is_kws_offset_in_range(int8_t wakeup_offset_01, int8_t cmd_offset_01)
{
    return wakeup_offset_01 >= SVC_AUDIO_KWS_SENSITIVITY_MIN
        && wakeup_offset_01 <= SVC_AUDIO_KWS_SENSITIVITY_MAX
        && cmd_offset_01 >= SVC_AUDIO_KWS_SENSITIVITY_MIN
        && cmd_offset_01 <= SVC_AUDIO_KWS_SENSITIVITY_MAX;
}

/* 两路灵敏度偏移是否与当前生效值相同。 */
static bool is_kws_unchanged(int8_t wakeup_offset_01, int8_t cmd_offset_01)
{
    return s_settings.kws_wakeup_offset_01 == wakeup_offset_01
        && s_settings.kws_cmd_offset_01 == cmd_offset_01;
}

/* 获取音频策略互斥量并确认服务仍可接受写操作。 */
static bool settings_write_lock(void)
{
    /* 互斥量尚未创建时不能进入写事务。 */
    if (!s_settings_mutex)
    {
        return false;
    }

    xSemaphoreTake(s_settings_mutex, portMAX_DELAY);

    /* 等锁期间服务已关闭时释放互斥量并拒绝事务。 */
    if (!s_service_ready)
    {
        xSemaphoreGive(s_settings_mutex);
        return false;
    }
    return true;
}

/* 把生效音量投递到事件总线；投递失败只记录，不回滚已确认的硬件与 Flash。 */
static void volume_notify(int volume)
{
    esp_err_t err = app_event_post_data(APP_EVT_VOLUME_CHANGED, &volume, sizeof(volume));

    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "Volume notify dropped: %s", esp_err_to_name(err));
    }
}

/* 把当前生效的音量曲线下发 US673。 */
static esp_err_t apply_volume_curve_locked(void)
{
    return drv_us673_set_volume_curve(s_settings.volume_curve.type, s_settings.volume_curve.params);
}

/* 把当前生效的两路灵敏度偏移下发 US673。 */
static esp_err_t apply_kws_sensitivity_locked(void)
{
    return drv_us673_set_kws_sensitivity(s_settings.kws_wakeup_offset_01,
                                         s_settings.kws_cmd_offset_01);
}

/* 按总使能与麦克风偏好向 US673 下发最终麦克风状态。 */
static esp_err_t apply_mic_locked(void)
{
    bool enabled = is_mic_enabled_locked(); /* 硬件最终麦克风状态。 */

    return drv_us673_set_wake_enable(enabled);
}

/* 按总使能与扬声器偏好向 US673 下发最终静音状态。 */
static esp_err_t apply_speaker_locked(void)
{
    bool muted = is_speaker_muted_locked(); /* 硬件最终静音状态。 */

    /* 扬声器即将恢复输出时先同步目标音量，避免解除静音后沿用旧值。 */
    if (!muted)
    {
        esp_err_t volume_err = drv_us673_set_volume((uint8_t)s_settings.volume); /* 音量控制帧下发结果。 */

        /* 音量无法应用时不得继续解除静音。 */
        if (volume_err != ESP_OK)
        {
            return volume_err;
        }
    }
    return drv_us673_set_speaker_muted(muted);
}

/* 启动时下发音量曲线与音量/静音：要求静音就立即静音，允许播放只同步音量。 */
static esp_err_t apply_startup_level_locked(void)
{
    esp_err_t err; /* 音量或静音状态的下发结果。 */

    /* 每次启动都下发一次曲线（类型 0 表示恢复默认表），让 US673 的增益表从确定状态开始。 */
    esp_err_t curve_err = apply_volume_curve_locked();
    if (curve_err != ESP_OK)
    {
        joyinside_log_warn(TAG, "Startup volume curve apply failed: %s", esp_err_to_name(curve_err));
    }

    joyinside_log_info(TAG, "Startup audio: curve=%u volume=%d muted=%d",
                       (unsigned)s_settings.volume_curve.type, s_settings.volume,
                       is_speaker_muted_locked() ? 1 : 0);

    /* 要求静音时立即同步 US673，保证启动阶段不输出声音。 */
    if (is_speaker_muted_locked())
    {
        err = drv_us673_set_speaker_muted(true);
    }
    /* 允许播放时只同步音量，功放留给首次实际播放打开，避免放大 DAC 冷启动瞬态。 */
    else
    {
        err = drv_us673_set_volume((uint8_t)s_settings.volume);
    }

    /* 旧版 US673 执行 0x0119 但不回包，启动时按成功处理以保住 OTA 能力。 */
    if (err == ESP_ERR_TIMEOUT)
    {
        joyinside_log_warn(TAG, "0x0119 response timeout; continuing for legacy US673 OTA");
        err = ESP_OK;
    }
    /* 曲线失败仍然上报，避免把“没下发成功”伪装成启动成功。 */
    return curve_err != ESP_OK ? curve_err : err;
}

/* 启动时恢复 US673 的音量、静音、灵敏度偏移与麦克风状态。 */
static esp_err_t apply_startup_audio_locked(void)
{
    esp_err_t err = apply_startup_level_locked(); /* 启动音量与静音状态的应用结果。 */

    /* 灵敏度偏移必须先于麦克风使能下发，保证唤醒打开时已用新阈值。 */
    if (err == ESP_OK)
    {
        err = apply_kws_sensitivity_locked();
    }
    if (err == ESP_OK)
    {
        err = apply_mic_locked();
    }
    return err;
}

/* 装入编译期默认值；Flash 中没有记录时保持这些值。 */
static void settings_load_defaults(void)
{
    s_settings.volume = AUDIO_VOLUME_DEFAULT;
    s_settings.audio_enabled = true;
    s_settings.mic_enabled = true;
    s_settings.speaker_enabled = true;
#ifdef CONFIG_DIALOGUE_MULITI
    s_settings.full_duplex = true;
#else
    s_settings.full_duplex = false;
#endif
}

/* 从 Flash 读回各开关量，缺失项保留 settings_load_defaults 装入的默认值。 */
static void settings_load_switches(void)
{
    (void)dev_info_get(KV_DEV_VOL, (char *)&s_settings.volume, sizeof(s_settings.volume));
    (void)dev_info_get(KV_AUDIO_ENABLE, (char *)&s_settings.audio_enabled, sizeof(s_settings.audio_enabled));
    (void)dev_info_get(KV_MIC_ENABLE, (char *)&s_settings.mic_enabled, sizeof(s_settings.mic_enabled));
    (void)dev_info_get(KV_SPEAKER_ENABLE, (char *)&s_settings.speaker_enabled,
                       sizeof(s_settings.speaker_enabled));
    (void)dev_info_get(KV_FULL_DUPLEX, (char *)&s_settings.full_duplex, sizeof(s_settings.full_duplex));
}

/* 判断曲线类型和参数是否落在协议允许范围；坏值不能让 US673 算出零增益。 */
static bool is_volume_curve_valid(const svc_audio_volume_curve_t *curve)
{
    /* 未知类型按坏记录处理。 */
    if (curve->type > SVC_AUDIO_VOLUME_CURVE_TYPE_CUSTOM)
    {
        return false;
    }
    /* 类型 0 表示默认表，不需要参数。 */
    if (curve->type == SVC_AUDIO_VOLUME_CURVE_TYPE_DEFAULT)
    {
        return true;
    }
    /* 对数曲线：max、min 必须在 dB 范围内且 max 不小于 min，k 不能为负或过大。 */
    if (curve->type == SVC_AUDIO_VOLUME_CURVE_TYPE_LOG)
    {
        return curve->params[0] >= SVC_AUDIO_CURVE_DB_MIN
            && curve->params[0] <= SVC_AUDIO_CURVE_DB_MAX
            && curve->params[1] >= SVC_AUDIO_CURVE_DB_MIN
            && curve->params[1] <= SVC_AUDIO_CURVE_DB_MAX
            && curve->params[0] >= curve->params[1]
            && curve->params[2] >= 0
            && curve->params[2] <= SVC_AUDIO_CURVE_K_MAX;
    }
    /* 自定义曲线：11 个采样点都必须落在 dB 范围内。 */
    for (int i = 0; i < SVC_AUDIO_VOLUME_CURVE_PARAM_MAX; i++)
    {
        if (curve->params[i] < SVC_AUDIO_CURVE_DB_MIN || curve->params[i] > SVC_AUDIO_CURVE_DB_MAX)
        {
            return false;
        }
    }
    return true;
}

/* 从 Flash 读回音量曲线；没有记录或记录不可用时退回 US673 默认音量表。 */
static void settings_load_curve(void)
{
    /* 曲线参数先清零，Flash 中没有记录时保持 US673 默认音量表。 */
    memset(&s_settings.volume_curve, 0, sizeof(s_settings.volume_curve));

    /* 读失败说明没有记录，保持默认表即可。 */
    if (dev_info_get(KV_VOLUME_CURVE, (char *)&s_settings.volume_curve,
                     sizeof(s_settings.volume_curve)) != ESP_OK)
    {
        return;
    }

    /* 记录存在但参数越界时丢弃，避免坏曲线把扬声器算成静音。 */
    if (!is_volume_curve_valid(&s_settings.volume_curve))
    {
        joyinside_log_warn(TAG, "Stored volume curve invalid (type=%u), use default table",
                           (unsigned)s_settings.volume_curve.type);
        memset(&s_settings.volume_curve, 0, sizeof(s_settings.volume_curve));
        /* 坏记录留在 Flash 会被旧固件再次下发，直接删除。 */
        (void)dev_info_del(KV_VOLUME_CURVE);
    }
}

/* 从 Flash 读回两路灵敏度偏移；任一路越界时整体按 0/0 即沿用默认阈值处理。 */
static void settings_load_kws(void)
{
    int8_t stored_kws[2] = {0, 0}; /* Flash 中两路偏移合并成的一条记录，无记录时为 0/0。 */

    (void)dev_info_get(KV_KWS_SENSITIVITY, (char *)stored_kws, sizeof(stored_kws));
    s_settings.kws_wakeup_offset_01 = stored_kws[0];
    s_settings.kws_cmd_offset_01 = stored_kws[1];

    /* 越界记录不下发给 US673，整体按 0/0 处理。 */
    if (!is_kws_offset_in_range(s_settings.kws_wakeup_offset_01, s_settings.kws_cmd_offset_01))
    {
        joyinside_log_warn(TAG, "KWS sensitivity record %d/%d out of range, use 0/0",
                           (int)s_settings.kws_wakeup_offset_01,
                           (int)s_settings.kws_cmd_offset_01);
        s_settings.kws_wakeup_offset_01 = 0;
        s_settings.kws_cmd_offset_01 = 0;
    }
}

/* 从 Flash 装入音频策略，缺失项保留兼容默认值。 */
static void settings_load(void)
{
    settings_load_defaults();
    settings_load_switches();
    settings_load_curve();
    settings_load_kws();
    s_settings.volume = normalize_volume(s_settings.volume);
}

/* 准备音频策略互斥量，并装入设备保存的设置。 */
static esp_err_t settings_init(void)
{
    /* 静态互斥量首次初始化时创建，后续复用以避免并发删除。 */
    if (!s_settings_mutex)
    {
        s_settings_mutex = xSemaphoreCreateMutexStatic(&s_settings_mutex_storage);
    }

    /* 互斥量创建失败时禁止启动音频服务。 */
    if (!s_settings_mutex)
    {
        return ESP_ERR_NO_MEM;
    }

    xSemaphoreTake(s_settings_mutex, portMAX_DELAY);
    s_service_ready = false;
    settings_load();
    xSemaphoreGive(s_settings_mutex);
    return ESP_OK;
}

/* 标记音频策略已可接受写事务。 */
static void settings_mark_ready(void)
{
    xSemaphoreTake(s_settings_mutex, portMAX_DELAY);
    s_service_ready = true;
    xSemaphoreGive(s_settings_mutex);
}

/* 下发音量并写入 Flash，失败时回滚硬件；返回本次设置结果。 */
static esp_err_t volume_commit(int volume, int previous, bool output_enabled)
{
    esp_err_t err = ESP_OK; /* 本次音量硬件应用和 Flash 写入结果。 */

    /* 扬声器当前有效时先确认音量控制帧已进入 CIAS 队列。 */
    if (output_enabled)
    {
        err = drv_us673_set_volume((uint8_t)volume);
    }
    /* 硬件接受或当前静音时再写入 Flash。 */
    if (err == ESP_OK)
    {
        err = dev_info_set(KV_DEV_VOL, &volume, sizeof(volume));
    }
    /* 硬件与 Flash 均成功时才提交唯一策略状态。 */
    if (err == ESP_OK)
    {
        s_settings.volume = volume;
    }
    /* 写入 Flash 失败且硬件已更新时尽力恢复旧音量。 */
    else if (output_enabled)
    {
        (void)drv_us673_set_volume((uint8_t)previous);
    }
    return err;
}

/* 下发曲线并写入 Flash，失败时恢复原曲线并重建 US673 参数。 */
static esp_err_t volume_curve_commit(const svc_audio_volume_curve_t *curve)
{
    svc_audio_volume_curve_t previous = s_settings.volume_curve; /* 失败时恢复的原曲线。 */

    s_settings.volume_curve = *curve;
    esp_err_t err = apply_volume_curve_locked(); /* 曲线下发结果。 */

    /* 控制帧进入 CIAS 队列时把曲线写入 Flash，供下次开机下发。 */
    if (err == ESP_OK)
    {
        err = dev_info_set(KV_VOLUME_CURVE, &s_settings.volume_curve, sizeof(s_settings.volume_curve));
    }
    /* 下发或写入 Flash 失败时恢复原曲线并重建 US673 的曲线参数。 */
    if (err != ESP_OK)
    {
        s_settings.volume_curve = previous;
        (void)apply_volume_curve_locked();
    }
    return err;
}

/* 下发两路灵敏度偏移并合并成一条 2 字节记录写入 Flash，失败时恢复原偏移。 */
static esp_err_t kws_sensitivity_commit(int8_t wakeup_offset_01, int8_t cmd_offset_01)
{
    int8_t previous_wakeup = s_settings.kws_wakeup_offset_01; /* 失败时恢复的原唤醒词偏移。 */
    int8_t previous_cmd = s_settings.kws_cmd_offset_01;       /* 失败时恢复的原命令词偏移。 */

    s_settings.kws_wakeup_offset_01 = wakeup_offset_01;
    s_settings.kws_cmd_offset_01 = cmd_offset_01;
    esp_err_t err = apply_kws_sensitivity_locked(); /* 两路灵敏度偏移下发结果。 */

    /* 两路同属一轮设置，合并成一条记录写入 Flash，供下次开机下发。 */
    if (err == ESP_OK)
    {
        uint8_t stored[2] =
        {
            (uint8_t)wakeup_offset_01, /* 唤醒词灵敏度偏移 */
            (uint8_t)cmd_offset_01,    /* 命令词灵敏度偏移 */
        };
        err = dev_info_set(KV_KWS_SENSITIVITY, stored, sizeof(stored));
    }
    /* 失败时恢复内存中的原偏移，主机重发同一组偏移仍会重新下发并写入 Flash。 */
    if (err != ESP_OK)
    {
        s_settings.kws_wakeup_offset_01 = previous_wakeup;
        s_settings.kws_cmd_offset_01 = previous_cmd;
    }
    return err;
}

/* 把 US673 唤醒上报转成应用事件；投递失败时立即应答驱动以结束本次唤醒。 */
static void on_us673_wake(void *ctx)
{
    (void)ctx;

    if (app_event_post(APP_EVT_WAKEUP) != ESP_OK)
    {
        drv_us673_wake_acknowledge();
        joyinside_log_warn(TAG, "Wake event dropped");
    }
}

/* 把离线命令词转交应用事件总线。 */
static void on_us673_offline_keyword(const uint8_t *data, uint16_t len, void *ctx)
{
    (void)ctx;

    if (app_event_post_data(APP_EVT_OFFLINE_KEYWORD, data, len) != ESP_OK)
    {
        joyinside_log_warn(TAG, "Offline keyword event dropped");
    }
}

/* 上报离线识别超时；投递失败时直接关闭离线识别麦克风。 */
static void on_us673_offline_asr_timeout(void *ctx)
{
    (void)ctx;

    if (app_event_post(APP_EVT_OFFLINE_ASR_TIMEOUT) != ESP_OK)
    {
        joyinside_log_warn(TAG, "Offline ASR timeout event dropped");

        /* 麦克风停止命令入队失败时记录异常。 */
        if (!drv_us673_mic_stop())
        {
            joyinside_log_warn(TAG, "Failed to queue offline MIC stop");
        }
    }
}

/* 在驱动上下文中非阻塞通知 AI 回复播放结束。 */
static void on_us673_reply_finished(void *ctx)
{
    (void)ctx;
    app_event_post(APP_EVT_AI_REPLY_FINISHED);
}

/* 把 US673 中途重启通知应用层。 */
static void on_us673_restarted(void *ctx)
{
    (void)ctx;

    if (app_event_post(APP_EVT_US673_RESTARTED) != ESP_OK)
    {
        joyinside_log_warn(TAG, "US673 restart event dropped");
    }
}

/* 回答驱动查询：麦克风与唤醒是否允许。 */
static bool on_audio_enabled(void *ctx)
{
    (void)ctx;
    return is_mic_enabled_locked();
}

/* 回答驱动查询：是否多轮对话。 */
static bool on_multi_dialogue(void *ctx)
{
    (void)ctx;
    return s_settings.full_duplex;
}

/**
 * @brief 限制设备音量、写入 Flash 并发布变更。
 * @param requested_volume 请求设置的原始音量。
 * @param applied_volume 非空时接收限制到 10～100 后的最终音量。
 * @return ESP_OK 成功，其他值表示服务未初始化、存储或事件投递失败。
 */
esp_err_t svc_audio_set_volume(int requested_volume, int *applied_volume)
{
    int volume = normalize_volume(requested_volume); /* 限制到设备范围后的目标音量。 */

    /* 音频服务尚未就绪或正在关闭时拒绝音量设置。 */
    if (!settings_write_lock())
    {
        return ESP_ERR_INVALID_STATE;
    }
    int previous = s_settings.volume; /* 写入 Flash 失败时用于恢复硬件的原目标音量。 */
    bool output_enabled = is_speaker_output_enabled_locked(); /* 当前是否需要同步硬件音量。 */

    esp_err_t err = volume_commit(volume, previous, output_enabled); /* 本次音量硬件应用和 Flash 写入结果。 */

    xSemaphoreGive(s_settings_mutex);

    /* 音量设置失败时记录具体错误。 */
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "Set volume failed: %s", esp_err_to_name(err));
        return err;
    }
    volume_notify(volume);

    /* 调用方需要最终音量时返回生效值。 */
    if (applied_volume)
    {
        *applied_volume = volume;
    }
    return ESP_OK;
}

/**
 * @brief 读取音频服务保存的目标音量。
 * @return 10～100之间的目标音量。
 */
int svc_audio_get_volume(void)
{
    int volume = s_settings.volume; /* 无互斥量时使用初始化阶段的当前值。 */

    /* 服务已初始化时在互斥区读取跨任务状态。 */
    if (s_settings_mutex)
    {
        xSemaphoreTake(s_settings_mutex, portMAX_DELAY);
        volume = s_settings.volume;
        xSemaphoreGive(s_settings_mutex);
    }
    return volume;
}

/**
 * @brief 设置音频总使能并原子恢复麦克风与扬声器独立偏好。
 * @param[in] enabled true表示总使能开启，false表示全部禁用。
 * @return ESP_OK表示硬件应用与 Flash 写入均成功；其他值表示失败。
 */
esp_err_t svc_audio_set_enabled(bool enabled)
{
    /* 音频服务尚未就绪或正在关闭时拒绝设置。 */
    if (!settings_write_lock())
    {
        return ESP_ERR_INVALID_STATE;
    }
    bool previous = s_settings.audio_enabled; /* 设置失败时恢复的原总使能状态。 */
    s_settings.audio_enabled = enabled;
    esp_err_t err = apply_speaker_locked(); /* 扬声器有效状态应用结果。 */

    /* 扬声器状态已确认时再应用麦克风状态。 */
    if (err == ESP_OK)
    {
        err = apply_mic_locked();
    }
    /* 两路硬件状态均已接受时将总开关写入 Flash。 */
    if (err == ESP_OK)
    {
        err = dev_info_set(KV_AUDIO_ENABLE, &enabled, sizeof(enabled));
    }
    /* 硬件或写入 Flash 失败时恢复原状态，避免目标状态与 Flash 分裂。 */
    if (err != ESP_OK)
    {
        s_settings.audio_enabled = previous;
        (void)apply_speaker_locked();
        (void)apply_mic_locked();
    }
    xSemaphoreGive(s_settings_mutex);
    return err;
}

/**
 * @brief 查询音频总使能目标状态。
 * @return true表示总使能开启，false表示关闭。
 */
bool svc_audio_is_enabled(void)
{
    bool enabled = s_settings.audio_enabled; /* 无互斥量时使用初始化阶段的当前值。 */

    /* 服务已初始化时在互斥区读取跨任务状态。 */
    if (s_settings_mutex)
    {
        xSemaphoreTake(s_settings_mutex, portMAX_DELAY);
        enabled = s_settings.audio_enabled;
        xSemaphoreGive(s_settings_mutex);
    }
    return enabled;
}

/**
 * @brief 设置扬声器独立静音偏好并等待US673确认。
 * @param[in] muted true表示静音，false表示解除静音。
 * @return ESP_OK表示成功；其他值表示硬件或写入 Flash 失败。
 */
esp_err_t svc_audio_set_speaker_muted(bool muted)
{
    /* 音频服务尚未就绪或正在关闭时拒绝设置。 */
    if (!settings_write_lock())
    {
        return ESP_ERR_INVALID_STATE;
    }
    bool previous = s_settings.speaker_enabled; /* 设置失败时恢复的原扬声器偏好。 */
    bool enabled = !muted; /* 与既有 Flash 记录兼容的扬声器使能值。 */
    s_settings.speaker_enabled = enabled;
    esp_err_t err = apply_speaker_locked(); /* 扬声器最终静音状态应用结果。 */

    /* US673已确认时将独立使能偏好写入 Flash。 */
    if (err == ESP_OK)
    {
        err = dev_info_set(KV_SPEAKER_ENABLE, &enabled, sizeof(enabled));
    }
    /* 应用或写入 Flash 失败时恢复原偏好和硬件状态。 */
    if (err != ESP_OK)
    {
        s_settings.speaker_enabled = previous;
        (void)apply_speaker_locked();
    }
    xSemaphoreGive(s_settings_mutex);
    return err;
}

/**
 * @brief 查询扬声器独立静音偏好。
 * @return true表示静音，false表示未静音。
 */
bool svc_audio_is_speaker_muted(void)
{
    bool muted = !s_settings.speaker_enabled; /* 无互斥量时使用初始化阶段的当前偏好。 */

    /* 服务已初始化时在互斥区读取跨任务状态。 */
    if (s_settings_mutex)
    {
        xSemaphoreTake(s_settings_mutex, portMAX_DELAY);
        muted = !s_settings.speaker_enabled;
        xSemaphoreGive(s_settings_mutex);
    }
    return muted;
}

/**
 * @brief 设置麦克风独立静音偏好。
 * @param[in] muted true表示静音，false表示解除静音。
 * @return ESP_OK表示成功；其他值表示写入 Flash 失败。
 */
esp_err_t svc_audio_set_mic_muted(bool muted)
{
    /* 音频服务尚未就绪或正在关闭时拒绝设置。 */
    if (!settings_write_lock())
    {
        return ESP_ERR_INVALID_STATE;
    }
    bool previous = s_settings.mic_enabled; /* 写入 Flash 失败时恢复的原麦克风偏好。 */
    bool enabled = !muted; /* 与既有 Flash 记录兼容的麦克风使能值。 */
    s_settings.mic_enabled = enabled;
    esp_err_t err = apply_mic_locked(); /* 麦克风有效状态下发结果。 */

    /* 控制帧已进入 CIAS 队列时将麦克风偏好写入 Flash。 */
    if (err == ESP_OK)
    {
        err = dev_info_set(KV_MIC_ENABLE, &enabled, sizeof(enabled));
    }
    /* 应用或写入 Flash 失败时恢复原偏好和硬件状态。 */
    if (err != ESP_OK)
    {
        s_settings.mic_enabled = previous;
        (void)apply_mic_locked();
    }
    xSemaphoreGive(s_settings_mutex);
    return err;
}

/**
 * @brief 查询麦克风独立静音偏好。
 * @return true表示静音，false表示未静音。
 */
bool svc_audio_is_mic_muted(void)
{
    bool muted = !s_settings.mic_enabled; /* 无互斥量时使用初始化阶段的当前偏好。 */

    /* 服务已初始化时在互斥区读取跨任务状态。 */
    if (s_settings_mutex)
    {
        xSemaphoreTake(s_settings_mutex, portMAX_DELAY);
        muted = !s_settings.mic_enabled;
        xSemaphoreGive(s_settings_mutex);
    }
    return muted;
}

/**
 * @brief 设置全双工对话模式并写入 Flash。
 * @param[in] enabled true表示全双工多轮，false表示单轮。
 * @return ESP_OK表示成功；其他值表示写入 Flash 失败。
 */
esp_err_t svc_audio_set_full_duplex(bool enabled)
{
    /* 音频服务尚未就绪或正在关闭时拒绝设置。 */
    if (!settings_write_lock())
    {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = dev_info_set(KV_FULL_DUPLEX, &enabled, sizeof(enabled)); /* 对话模式写入 Flash 结果。 */

    /* 成功写入 Flash 后更新唯一状态并同步 US673 驱动。 */
    if (err == ESP_OK)
    {
        s_settings.full_duplex = enabled;
        drv_us673_set_multi_dialogue(enabled);
    }
    xSemaphoreGive(s_settings_mutex);
    return err;
}

/**
 * @brief 查询全双工对话模式。
 * @return true表示全双工多轮，false表示单轮。
 */
bool svc_audio_is_full_duplex(void)
{
    bool enabled = s_settings.full_duplex; /* 无互斥量时使用初始化阶段的当前模式。 */

    /* 服务已初始化时在互斥区读取跨任务状态。 */
    if (s_settings_mutex)
    {
        xSemaphoreTake(s_settings_mutex, portMAX_DELAY);
        enabled = s_settings.full_duplex;
        xSemaphoreGive(s_settings_mutex);
    }
    return enabled;
}

/**
 * @brief 设置扬声器音量曲线并写入 Flash。
 * @param[in] curve 曲线类型与参数；默认表类型表示恢复 US673 默认音量表并清除 Flash 中保存的曲线。
 * @return ESP_OK表示已下发并写入 Flash；其他值表示参数、服务状态、Flash 或硬件错误。
 */
esp_err_t svc_audio_set_volume_curve(const svc_audio_volume_curve_t *curve)
{
    /* 曲线指针为空时拒绝设置。 */
    if (!curve)
    {
        return ESP_ERR_INVALID_ARG;
    }
    /* 曲线类型或参数越界时拒绝设置，避免坏值写进 Flash 后开机静音。 */
    if (!is_volume_curve_valid(curve))
    {
        return ESP_ERR_INVALID_ARG;
    }
    /* 音频服务尚未就绪或正在关闭时拒绝设置。 */
    if (!settings_write_lock())
    {
        return ESP_ERR_INVALID_STATE;
    }
    /* 曲线与当前生效值相同时不重复下发和写入 Flash。 */
    if (memcmp(&s_settings.volume_curve, curve, sizeof(*curve)) == 0)
    {
        xSemaphoreGive(s_settings_mutex);
        return ESP_OK;
    }

    esp_err_t err = volume_curve_commit(curve); /* 曲线下发与 Flash 写入结果。 */

    xSemaphoreGive(s_settings_mutex);

    /* 下发或写入 Flash 失败时记录具体错误。 */
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "Set volume curve failed: %s", esp_err_to_name(err));
        return err;
    }
    joyinside_log_info(TAG, "Volume curve: type=%u", (unsigned)curve->type);
    return ESP_OK;
}

/**
 * @brief 分别设置唤醒词与命令词的灵敏度偏移并写入 Flash。
 *
 * US673 的唤醒词与离线命令词默认阈值均为 -4，两路偏移分别除以 10.0 后叠加在该默认值上。
 *
 * @param[in] wakeup_offset_01 唤醒词灵敏度偏移，单位 0.1，取值 -100～100 即 -10.0～+10.0。
 * @param[in] cmd_offset_01 命令词灵敏度偏移，单位 0.1，取值 -100～100 即 -10.0～+10.0。
 * @return ESP_OK表示已下发并写入 Flash；其他值表示参数、服务状态、Flash 或硬件错误。
 */
esp_err_t svc_audio_set_kws_sensitivity(int8_t wakeup_offset_01, int8_t cmd_offset_01)
{
    /* 任一路偏移超出 -100～100 时拒绝设置。 */
    if (!is_kws_offset_in_range(wakeup_offset_01, cmd_offset_01))
    {
        return ESP_ERR_INVALID_ARG;
    }
    /* 音频服务尚未就绪或正在关闭时拒绝设置。 */
    if (!settings_write_lock())
    {
        return ESP_ERR_INVALID_STATE;
    }
    /* 主机写入的两路偏移都与当前生效值相同时不重复下发和写入 Flash。 */
    if (is_kws_unchanged(wakeup_offset_01, cmd_offset_01))
    {
        xSemaphoreGive(s_settings_mutex);
        return ESP_OK;
    }

    esp_err_t err = kws_sensitivity_commit(wakeup_offset_01, cmd_offset_01); /* 偏移下发与 Flash 写入结果。 */

    xSemaphoreGive(s_settings_mutex);

    /* 下发或写入 Flash 失败时记录具体错误。 */
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "Set kws sensitivity failed: %s", esp_err_to_name(err));
        return err;
    }
    joyinside_log_info(TAG, "KWS sensitivity: wakeup=%d cmd=%d (unit 0.1)",
                       (int)wakeup_offset_01, (int)cmd_offset_01);
    return ESP_OK;
}

/* 初始化 US673 驱动、应用启动音频状态并设置输入增益；任一步失败时释放驱动。 */
static esp_err_t svc_audio_init_driver(void)
{
    esp_err_t err = drv_us673_init(&k_us673_config); /* 驱动初始化结果。 */

    /* 驱动初始化失败时直接返回，互斥量留给后续重试。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Init failed: drv_us673_init returned %s", esp_err_to_name(err));
        return err;
    }

    xSemaphoreTake(s_settings_mutex, portMAX_DELAY);
    err = apply_startup_audio_locked();
    xSemaphoreGive(s_settings_mutex);

    /* US673 未接受启动音频状态时终止初始化，禁止状态假成功。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Init failed: startup audio state not applied: %s", esp_err_to_name(err));
        drv_us673_deinit();
        return err;
    }

    drv_us673_set_mic_aec_gain(SVC_AUDIO_DEFAULT_MIC_GAIN, SVC_AUDIO_DEFAULT_AEC_GAIN);
    return ESP_OK;
}

/**
 * @brief 初始化US673、音频策略状态和结果事件回调。
 *
 * @param[in] ctx 服务上下文，本服务未使用。
 * @return 初始化成功返回 ESP_OK，资源初始化失败时返回对应错误码。
 */
static esp_err_t svc_audio_init(void *ctx)
{
    (void)ctx;

    esp_err_t err = settings_init(); /* 音频设置准备结果。 */

    /* 音频设置准备失败时禁止继续初始化驱动。 */
    if (err != ESP_OK)
    {
        return err;
    }

    err = svc_audio_init_driver();
    if (err != ESP_OK)
    {
        return err;
    }

    settings_mark_ready();
    joyinside_log_info(TAG,
                       "Init 'svc_audio': enabled=%d speaker_muted=%d mic_muted=%d full_duplex=%d",
                       (int)s_settings.audio_enabled,
                       (int)!s_settings.speaker_enabled,
                       (int)!s_settings.mic_enabled,
                       (int)s_settings.full_duplex);
    return ESP_OK;
}

/**
 * @brief 发布启动时恢复的目标音量，使硬件与外部通知使用同一入口。
 *
 * @param[in] ctx 服务上下文，本服务未使用。
 * @return 音量设置结果。
 */
static esp_err_t svc_audio_start(void *ctx)
{
    (void)ctx;
    int volume = s_settings.volume; /* 启动时恢复的目标音量。 */

    return app_event_post_data(APP_EVT_VOLUME_CHANGED, &volume, sizeof(volume));
}

/**
 * @brief 释放US673驱动及音频策略互斥量。
 *
 * @param[in] ctx 服务上下文，本服务未使用。
 * @return 固定返回 ESP_OK。
 */
static esp_err_t svc_audio_deinit(void *ctx)
{
    (void)ctx;

    /* 阻止新的写事务，并等待已进入的事务离开音频策略临界区。 */
    if (s_settings_mutex)
    {
        xSemaphoreTake(s_settings_mutex, portMAX_DELAY);
        s_service_ready = false;
        xSemaphoreGive(s_settings_mutex);
    }
    drv_us673_deinit();
    return ESP_OK;
}

/**
 * @brief 返回音频服务注册信息。
 *
 * @return 指向音频服务静态描述符的指针。
 */
const app_service_t *svc_audio_service(void)
{
    return &s_service;
}
