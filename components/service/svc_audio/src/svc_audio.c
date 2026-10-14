#include "svc_audio.h"

#include <stdint.h>
#include <string.h>

#include "app_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "joyinside_log.h"

#include "drv_us673.h"
#include "svc_dev_info.h"

/* 音频服务日志标签。 */
static const char *TAG = "svc_audio";

/* 默认麦克风增益。 */
#define SVC_AUDIO_DEFAULT_MIC_GAIN 10
/* 默认回声消除增益。 */
#define SVC_AUDIO_DEFAULT_AEC_GAIN 10

/* 音频策略状态的唯一所有者。 */
static struct
{
    int volume;           /* 解除静音后恢复的目标音量。 */
    bool audio_enabled;   /* 音频总使能目标状态。 */
    bool mic_enabled;     /* MIC独立使能偏好。 */
    bool speaker_enabled; /* 扬声器独立使能偏好。 */
    bool full_duplex;     /* 全双工多轮对话模式。 */
    svc_audio_volume_curve_t volume_curve; /* 扬声器音量曲线：默认表、对数或自定义。 */
    int8_t kws_wakeup_offset_01; /* 唤醒词灵敏度偏移，单位 0.1，叠加在 US673 默认阈值 -4 上。 */
    int8_t kws_cmd_offset_01;    /* 命令词灵敏度偏移，单位 0.1，叠加在 US673 默认阈值 -4 上。 */
} s_settings;

/* 串行化音频策略读取、写入 Flash 与硬件应用。 */
static SemaphoreHandle_t s_settings_mutex;
/* 提供音频策略互斥量的静态存储。 */
static StaticSemaphore_t s_settings_mutex_storage;
/* 标记音频驱动与策略是否完成初始化并允许业务写入。 */
static bool s_service_ready;

/**
 * @brief 获取音频策略互斥量并确认服务仍可接受写操作。
 * @return true表示调用方已持锁；false表示服务未就绪且未持锁。
 */
static bool settings_write_lock(void)
{
    /* 静态互斥量尚未创建时不能进入写事务。 */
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

/**
 * @brief 在驱动接收任务中投递非阻塞唤醒事件。
 *
 * @param[in] ctx 驱动回调上下文，本回调未使用。
 *
 * @return 无。
 */
static void on_us673_wake(void *ctx)
{
    (void)ctx;

    /* 唤醒事件投递失败时，立即应答驱动以释放本次唤醒流程。 */
    if (app_event_post(APP_EVT_WAKEUP) != ESP_OK)
    {
        drv_us673_wake_acknowledge();
        joyinside_log_warn(TAG, "Wake event dropped");
    }
}

/**
 * @brief 将离线命令词转交应用事件总线。
 *
 * @param[in] data 离线命令词数据。
 * @param[in] len 离线命令词数据长度。
 * @param[in] ctx 驱动回调上下文，本回调未使用。
 *
 * @return 无。
 */
static void on_us673_offline_keyword(const uint8_t *data, uint16_t len, void *ctx)
{
    (void)ctx;

    /* 离线命令词事件投递失败时记录丢弃情况。 */
    if (app_event_post_data(APP_EVT_OFFLINE_KEYWORD, data, len) != ESP_OK)
    {
        joyinside_log_warn(TAG, "Offline keyword event dropped");
    }
}

/**
 * @brief 上报离线识别超时，投递失败时关闭麦克风。
 *
 * @param[in] ctx 驱动回调上下文，本回调未使用。
 *
 * @return 无。
 */
static void on_us673_offline_asr_timeout(void *ctx)
{
    (void)ctx;

    /* 超时事件投递失败时，直接尝试停止离线识别麦克风。 */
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

/**
 * @brief 在驱动上下文中非阻塞通知 AI 回复播放结束。
 *
 * @param[in] ctx 驱动回调上下文，本回调未使用。
 *
 * @return 无。
 */
static void on_us673_reply_finished(void *ctx)
{
    (void)ctx;
    app_event_post(APP_EVT_AI_REPLY_FINISHED);
}

/**
 * @brief 将 US673 中途重启通知应用层。
 *
 * @param[in] ctx 驱动回调上下文，本回调未使用。
 *
 * @return 无。
 */
static void on_us673_restarted(void *ctx)
{
    (void)ctx;

    /* 重启事件投递失败时记录丢弃情况。 */
    if (app_event_post(APP_EVT_US673_RESTARTED) != ESP_OK)
    {
        joyinside_log_warn(TAG, "US673 restart event dropped");
    }
}

/**
 * @brief 返回编译期默认对话模式，供工厂配置在运行时覆盖。
 *
 * @param[in] ctx 驱动回调上下文，本回调未使用。
 *
 * @return true 表示默认多轮对话，false 表示默认单轮对话。
 */
static bool on_multi_dialogue(void *ctx)
{
    (void)ctx;
    return s_settings.full_duplex;
}

/**
 * @brief 返回MIC结合总使能与独立偏好后的有效状态。
 * @param[in] ctx 驱动回调上下文，本回调未使用。
 * @return true表示US673允许MIC与唤醒，false表示禁用。
 */
static bool on_audio_enabled(void *ctx)
{
    (void)ctx;
    return s_settings.audio_enabled && s_settings.mic_enabled;
}

/**
 * @brief 将请求音量限制到设备允许的 10%～100%。
 *
 * @param requested_volume 请求设置的原始音量。
 * @return 限制后的最终音量。
 */
static int normalize_volume(int64_t requested_volume)
{
    /* 请求值低于最低音量时返回 10%。 */
    if (requested_volume < AUDIO_VOLUME_MIN)
    {
        return AUDIO_VOLUME_MIN;
    }

    /* 请求值超过设备上限时返回 100%。 */
    if (requested_volume > AUDIO_VOLUME_MAX)
    {
        return AUDIO_VOLUME_MAX;
    }

    return (int)requested_volume;
}

/**
 * @brief 从NVS加载音频策略，缺失项保留兼容默认值。
 * @return 无。
 */
static void settings_load(void)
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

    (void)dev_info_get(KV_DEV_VOL, (char *)&s_settings.volume, sizeof(s_settings.volume));
    (void)dev_info_get(KV_AUDIO_ENABLE, (char *)&s_settings.audio_enabled, sizeof(s_settings.audio_enabled));
    (void)dev_info_get(KV_MIC_ENABLE, (char *)&s_settings.mic_enabled, sizeof(s_settings.mic_enabled));
    (void)dev_info_get(KV_SPEAKER_ENABLE, (char *)&s_settings.speaker_enabled, sizeof(s_settings.speaker_enabled));
    (void)dev_info_get(KV_FULL_DUPLEX, (char *)&s_settings.full_duplex, sizeof(s_settings.full_duplex));
    /* 曲线参数先清零，Flash 中没有记录时保持 US673 默认音量表。 */
    memset(&s_settings.volume_curve, 0, sizeof(s_settings.volume_curve));
    (void)dev_info_get(KV_VOLUME_CURVE, (char *)&s_settings.volume_curve, sizeof(s_settings.volume_curve));
    /* Flash 中记录的曲线类型超出协议定义时按默认表处理，避免异常记录下发到 US673。 */
    if (s_settings.volume_curve.type > SVC_AUDIO_VOLUME_CURVE_TYPE_CUSTOM)
    {
        memset(&s_settings.volume_curve, 0, sizeof(s_settings.volume_curve));
    }
    int8_t stored_kws[2] = {0, 0}; /* 从 Flash 读取的两路灵敏度偏移，两字节合并成一条记录；无记录时为 0/0 即沿用 US673 默认阈值。 */
    (void)dev_info_get(KV_KWS_SENSITIVITY, (char *)stored_kws, sizeof(stored_kws));
    s_settings.kws_wakeup_offset_01 = stored_kws[0];
    s_settings.kws_cmd_offset_01 = stored_kws[1];
    /* 读回的任一路偏移超出 -100～100 时整体按 0/0 处理，避免异常记录下发到 US673。 */
    if (s_settings.kws_wakeup_offset_01 < SVC_AUDIO_KWS_SENSITIVITY_MIN ||
        s_settings.kws_wakeup_offset_01 > SVC_AUDIO_KWS_SENSITIVITY_MAX ||
        s_settings.kws_cmd_offset_01 < SVC_AUDIO_KWS_SENSITIVITY_MIN ||
        s_settings.kws_cmd_offset_01 > SVC_AUDIO_KWS_SENSITIVITY_MAX)
    {
        joyinside_log_warn(TAG, "KWS sensitivity record %d/%d out of range, use 0/0",
                           (int)s_settings.kws_wakeup_offset_01,
                           (int)s_settings.kws_cmd_offset_01);
        s_settings.kws_wakeup_offset_01 = 0;
        s_settings.kws_cmd_offset_01 = 0;
    }
    s_settings.volume = normalize_volume(s_settings.volume);
}

/**
 * @brief 准备音频设置互斥量，并加载设备保存的设置。
 * @return ESP_OK表示准备完成；ESP_ERR_NO_MEM表示互斥量创建失败。
 */
static esp_err_t settings_init(void)
{
    /* 静态互斥量首次初始化时创建，后续生命周期复用以避免并发删除。 */
    if (!s_settings_mutex)
    {
        s_settings_mutex = xSemaphoreCreateMutexStatic(&s_settings_mutex_storage);
    }
    /* 静态互斥量创建失败时禁止启动音频服务。 */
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

/**
 * @brief 按总使能与扬声器偏好向US673应用最终静音状态。
 * @return ESP_OK表示US673已确认；其他值表示命令失败。
 */
static esp_err_t apply_speaker_locked(void)
{
    bool muted = !s_settings.audio_enabled || !s_settings.speaker_enabled; /* 硬件最终静音状态。 */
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

/**
 * @brief 按总使能与MIC偏好向US673应用最终麦克风状态。
 * @return ESP_OK表示控制帧已进入CIAS队列；其他值表示硬件未接受。
 */
static esp_err_t apply_mic_locked(void)
{
    bool enabled = s_settings.audio_enabled && s_settings.mic_enabled; /* 硬件最终MIC状态。 */
    return drv_us673_set_wake_enable(enabled);
}

/**
 * @brief 把当前生效的音量曲线下发US673。
 * @return ESP_OK表示控制帧已进入CIAS队列；其他值表示US673未接受。
 * @note 调用方必须持有s_settings_mutex。
 */
static esp_err_t apply_volume_curve_locked(void)
{
    return drv_us673_set_volume_curve(s_settings.volume_curve.type, s_settings.volume_curve.params);
}

/**
 * @brief 把当前生效的两路灵敏度偏移下发US673。
 * @return ESP_OK表示控制帧已进入CIAS队列；其他值表示US673未接受。
 * @note 调用方必须持有s_settings_mutex。
 */
static esp_err_t apply_kws_sensitivity_locked(void)
{
    return drv_us673_set_kws_sensitivity(s_settings.kws_wakeup_offset_01,
                                         s_settings.kws_cmd_offset_01);
}

/**
 * @brief 启动时恢复US673的音量、静音和MIC状态。
 * @return ESP_OK表示启动状态已应用；其他值表示US673未接受命令。
 * @note 调用方必须持有s_settings_mutex。
 */
static esp_err_t apply_startup_audio_locked(void)
{
    bool startup_muted = !s_settings.audio_enabled || !s_settings.speaker_enabled; /* 启动时是否必须立即保持扬声器静音。 */
    esp_err_t err; /* 启动音量、静音与MIC状态的应用结果。 */

    /* Flash 中保存了音量曲线时先下发，保证随后应用的音量按曲线换算增益。 */
    if (s_settings.volume_curve.type != SVC_AUDIO_VOLUME_CURVE_TYPE_DEFAULT)
    {
        err = apply_volume_curve_locked();
        /* 曲线未进入CIAS队列时不再应用音量与静音状态。 */
        if (err != ESP_OK)
        {
            return err;
        }
    }
    /* 保存下来的设置要求静音时立即同步US673，确保启动阶段不输出声音。 */
    if (startup_muted)
    {
        err = drv_us673_set_speaker_muted(true);
    }
    /* 保存下来的设置允许播放时只同步音量，PA由首次实际播放负责开启，避免提前开启后放大DAC冷启动瞬态。 */
    else
    {
        err = drv_us673_set_volume((uint8_t)s_settings.volume);
    }
    /* 旧版US673会执行0x0119但不回包；启动时保留驱动和OTA能力，运行期写入仍要求应答。 */
    if (err == ESP_ERR_TIMEOUT)
    {
        joyinside_log_warn(TAG, "0x0119 response timeout; continuing for legacy US673 OTA");
        err = ESP_OK;
    }
    /* 启动音量或静音状态已应用时，继续下发唤醒词与离线命令词灵敏度偏移。 */
    if (err == ESP_OK)
    {
        err = apply_kws_sensitivity_locked();
    }
    /* 灵敏度偏移已下发时恢复MIC有效状态，确保唤醒使能前US673已使用新阈值。 */
    if (err == ESP_OK)
    {
        err = apply_mic_locked();
    }
    return err;
}

/**
 * @brief 限制设备音量、写入 Flash 并发布变更。
 * @param requested_volume 请求设置的原始音量。
 * @param applied_volume 非空时接收限制后的最终音量。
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
    bool output_enabled = s_settings.audio_enabled && s_settings.speaker_enabled; /* 当前是否需要同步硬件音量。 */
    esp_err_t err = ESP_OK; /* 本次音量硬件应用和 Flash 写入结果。 */
    /* 扬声器当前有效时先确认音量控制帧已进入CIAS队列。 */
    if (output_enabled)
    {
        err = drv_us673_set_volume((uint8_t)volume);
    }
    /* 硬件接受或当前静音时再保存音量设置。 */
    if (err == ESP_OK)
    {
        err = dev_info_set(KV_DEV_VOL, &volume, sizeof(volume));
    }
    /* 硬件应用和 Flash 写入均成功时提交唯一策略状态。 */
    if (err == ESP_OK)
    {
        s_settings.volume = volume;
    }
    /* 写入 Flash 失败且硬件已更新时尽力恢复旧音量。 */
    else if (output_enabled)
    {
        (void)drv_us673_set_volume((uint8_t)previous);
    }
    xSemaphoreGive(s_settings_mutex);

    /* 音量设置失败时记录具体错误。 */
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "Set volume failed: %s", esp_err_to_name(err));
        return err;
    }

    esp_err_t event_err = app_event_post_data(APP_EVT_VOLUME_CHANGED,
                                              &volume,
                                              sizeof(volume)); /* 外部模块音量通知投递结果。 */
    /* 通知失败不回滚已经确认的硬件与NVS，但必须记录以便诊断。 */
    if (event_err != ESP_OK)
    {
        joyinside_log_warn(TAG, "Volume notify dropped: %s", esp_err_to_name(event_err));
    }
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
 * @brief 设置音频总使能并原子恢复MIC与扬声器独立偏好。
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
    /* 扬声器状态已确认时再应用MIC状态。 */
    if (err == ESP_OK)
    {
        err = apply_mic_locked();
    }
    /* 两路硬件状态均已接受时将总开关写入 Flash。 */
    if (err == ESP_OK)
    {
        err = dev_info_set(KV_AUDIO_ENABLE, &enabled, sizeof(enabled));
    }
    /* 硬件或写入 Flash 失败时恢复原状态，避免目标状态与NVS分裂。 */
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
    bool enabled = !muted; /* 与既有NVS兼容的扬声器使能值。 */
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
 * @brief 设置MIC独立静音偏好。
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
    bool previous = s_settings.mic_enabled; /* 写入 Flash 失败时恢复的原MIC偏好。 */
    bool enabled = !muted; /* 与既有NVS兼容的MIC使能值。 */
    s_settings.mic_enabled = enabled;
    esp_err_t err = apply_mic_locked(); /* MIC有效状态下发结果。 */
    /* 控制帧已进入CIAS队列时将 MIC 偏好写入 Flash。 */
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
 * @brief 查询MIC独立静音偏好。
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
    /* 成功写入 Flash 后更新唯一状态并同步US673驱动。 */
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
    /* 曲线类型不属于默认表、对数或自定义时拒绝设置。 */
    if (curve->type > SVC_AUDIO_VOLUME_CURVE_TYPE_CUSTOM)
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
    svc_audio_volume_curve_t previous = s_settings.volume_curve; /* 下发或写入 Flash 失败时恢复的原曲线。 */
    s_settings.volume_curve = *curve;
    esp_err_t err = apply_volume_curve_locked(); /* 曲线下发结果。 */
    /* 控制帧已进入CIAS队列时把曲线写入 Flash，供下次开机下发。 */
    if (err == ESP_OK)
    {
        err = dev_info_set(KV_VOLUME_CURVE, &s_settings.volume_curve, sizeof(s_settings.volume_curve));
    }
    /* 下发或写入 Flash 失败时恢复原曲线并重建 US673 的曲线参数。 */
    if (err != ESP_OK)
    {
        s_settings.volume_curve = previous;
        (void)apply_volume_curve_locked();
        xSemaphoreGive(s_settings_mutex);
        joyinside_log_warn(TAG, "Set volume curve failed: %s", esp_err_to_name(err));
        return err;
    }
    xSemaphoreGive(s_settings_mutex);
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
    if (wakeup_offset_01 < SVC_AUDIO_KWS_SENSITIVITY_MIN ||
        wakeup_offset_01 > SVC_AUDIO_KWS_SENSITIVITY_MAX ||
        cmd_offset_01 < SVC_AUDIO_KWS_SENSITIVITY_MIN ||
        cmd_offset_01 > SVC_AUDIO_KWS_SENSITIVITY_MAX)
    {
        return ESP_ERR_INVALID_ARG;
    }
    /* 音频服务尚未就绪或正在关闭时拒绝设置。 */
    if (!settings_write_lock())
    {
        return ESP_ERR_INVALID_STATE;
    }
    /* 主机写入的两路偏移都与当前生效值相同时不重复下发和写入 Flash。 */
    if (s_settings.kws_wakeup_offset_01 == wakeup_offset_01 &&
        s_settings.kws_cmd_offset_01 == cmd_offset_01)
    {
        xSemaphoreGive(s_settings_mutex);
        return ESP_OK;
    }
    int8_t previous_wakeup = s_settings.kws_wakeup_offset_01; /* 下发或写入 Flash 失败时恢复的原唤醒词偏移。 */
    int8_t previous_cmd = s_settings.kws_cmd_offset_01;       /* 下发或写入 Flash 失败时恢复的原命令词偏移。 */
    s_settings.kws_wakeup_offset_01 = wakeup_offset_01;
    s_settings.kws_cmd_offset_01 = cmd_offset_01;
    esp_err_t err = apply_kws_sensitivity_locked(); /* 两路灵敏度偏移下发结果。 */
    /* 控制帧已进入CIAS队列时把两路偏移合并成一条 2 字节记录写入 Flash，供下次开机下发。 */
    if (err == ESP_OK)
    {
        uint8_t stored[2] =
        {
            (uint8_t)wakeup_offset_01,  /* 唤醒词灵敏度偏移 */
            (uint8_t)cmd_offset_01      /* 命令词灵敏度偏移 */
        }; /* 写入 Flash 的两路灵敏度偏移，两路必须同属一轮设置 */
        err = dev_info_set(KV_KWS_SENSITIVITY, stored, sizeof(stored));
    }
    /* 失败时恢复内存中的原偏移，保证主机重发同一组偏移仍会重新下发和写入 Flash。 */
    if (err != ESP_OK)
    {
        s_settings.kws_wakeup_offset_01 = previous_wakeup;
        s_settings.kws_cmd_offset_01 = previous_cmd;
        xSemaphoreGive(s_settings_mutex);
        joyinside_log_warn(TAG, "Set kws sensitivity failed: %s", esp_err_to_name(err));
        return err;
    }
    xSemaphoreGive(s_settings_mutex);
    joyinside_log_info(TAG, "KWS sensitivity: wakeup=%d cmd=%d (unit 0.1)",
                       (int)wakeup_offset_01, (int)cmd_offset_01);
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

    esp_err_t err = settings_init(); /* 音频设置准备或后续US673命令的执行结果。 */
    /* 音频设置准备失败时禁止继续初始化驱动。 */
    if (err != ESP_OK)
    {
        return err;
    }

    /* cfg 配置US673事件回调，并从音频策略唯一状态源读取有效MIC和对话模式。 */
    drv_us673_config_t cfg =
    {
        .on_wake = on_us673_wake,
        .on_offline_keyword = on_us673_offline_keyword,
        .on_offline_asr_timeout = on_us673_offline_asr_timeout,
        .on_reply_finished = on_us673_reply_finished,
        .on_restarted = on_us673_restarted,
        .audio_enabled = on_audio_enabled,
        .multi_dialogue = on_multi_dialogue,
    };
    err = drv_us673_init(&cfg);

    /* 驱动初始化失败时直接返回，设置互斥量留给后续生命周期复用。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Init failed: drv_us673_init returned %s", esp_err_to_name(err));
        return err;
    }

    xSemaphoreTake(s_settings_mutex, portMAX_DELAY);
    err = apply_startup_audio_locked();
    xSemaphoreGive(s_settings_mutex);
    /* US673未接受启动音频状态时终止初始化，禁止状态假成功。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Init failed: startup audio state not applied: %s", esp_err_to_name(err));
        drv_us673_deinit();
        return err;
    }

    drv_us673_set_mic_aec_gain(SVC_AUDIO_DEFAULT_MIC_GAIN, SVC_AUDIO_DEFAULT_AEC_GAIN);

    xSemaphoreTake(s_settings_mutex, portMAX_DELAY);
    s_service_ready = true;
    xSemaphoreGive(s_settings_mutex);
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
    /* 阻止新写事务，并等待已进入的事务离开音频策略临界区。 */
    if (s_settings_mutex)
    {
        xSemaphoreTake(s_settings_mutex, portMAX_DELAY);
        s_service_ready = false;
        xSemaphoreGive(s_settings_mutex);
    }
    drv_us673_deinit();
    return ESP_OK;
}

/* s_service 描述音频服务的生命周期入口。 */
static const app_service_t s_service =
{
    .name = "svc_audio",
    .init = svc_audio_init,
    .start = svc_audio_start,
    .stop = NULL,
    .deinit = svc_audio_deinit,
    .ctx = NULL,
};

/**
 * @brief 返回音频服务注册信息。
 *
 * @return 指向音频服务静态描述符的指针。
 */
const app_service_t *svc_audio_service(void)
{
    return &s_service;
}
