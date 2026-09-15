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

/* 串行化跨任务音量事务。 */
static SemaphoreHandle_t s_volume_mutex;
/* 提供音量互斥量的静态存储。 */
static StaticSemaphore_t s_volume_mutex_storage;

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
#ifdef CONFIG_DIALOGUE_MULITI
    return true;
#else
    return false;
#endif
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
 * @brief 限制、持久化并发布设备音量。
 *
 * @param requested_volume 请求设置的原始音量。
 * @param applied_volume 非空时接收限制后的最终音量。
 * @return ESP_OK 成功，其他值表示服务未初始化、存储或事件投递失败。
 */
esp_err_t svc_audio_set_volume(int requested_volume, int *applied_volume)
{
    /* volume 保存限制到设备范围后的最终音量。 */
    int volume = normalize_volume(requested_volume);

    /* 音频服务尚未初始化时拒绝音量设置。 */
    if (s_volume_mutex == NULL)
    {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_volume_mutex, portMAX_DELAY);
    /* err 保存音量持久化及事件投递结果。 */
    esp_err_t err = dev_info_set(KV_DEV_VOL, &volume, sizeof(volume));

    /* 音量持久化成功时通知硬件应用新音量。 */
    if (err == ESP_OK)
    {
        err = app_event_post_data(APP_EVT_VOLUME_CHANGED, &volume, sizeof(volume));
    }
    xSemaphoreGive(s_volume_mutex);

    /* 音量设置失败时记录具体错误。 */
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "Set volume failed: %s", esp_err_to_name(err));
        return err;
    }

    /* 调用方需要最终音量时返回生效值。 */
    if (applied_volume != NULL)
    {
        *applied_volume = volume;
    }

    return ESP_OK;
}

/**
 * @brief 校验最终音量事件并同步到 US673。
 *
 * @param[in] evt 携带最终音量的应用事件。
 * @param[in] ctx 事件订阅上下文，本回调未使用。
 * @return 无。
 */
static void on_volume_changed(const app_event_t *evt, void *ctx)
{
    (void)ctx;

    /* volume 保存事件携带的最终音量。 */
    int volume = 0;
    /* payload 指向事件携带的音量数据。 */
    const void *payload = app_event_payload(evt);

    /* 事件长度错误或载荷为空时拒绝下发。 */
    if (evt->len != sizeof(volume) || payload == NULL)
    {
        joyinside_log_warn(TAG, "Volume changed: missing payload");
        return;
    }

    memcpy(&volume, payload, sizeof(volume));
    drv_us673_set_volume((uint8_t)volume);
}

/**
 * @brief 初始化 US673、音量互斥量和结果事件回调。
 *
 * @param[in] ctx 服务上下文，本服务未使用。
 * @return 初始化成功返回 ESP_OK，资源初始化失败时返回对应错误码。
 */
static esp_err_t svc_audio_init(void *ctx)
{
    (void)ctx;

    s_volume_mutex = xSemaphoreCreateMutexStatic(&s_volume_mutex_storage);

    /* 静态互斥量创建失败时禁止启动音频服务。 */
    if (s_volume_mutex == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    /* cfg 配置 US673 事件回调和对话模式查询入口。 */
    drv_us673_config_t cfg =
    {
        .on_wake = on_us673_wake,
        .on_offline_keyword = on_us673_offline_keyword,
        .on_offline_asr_timeout = on_us673_offline_asr_timeout,
        .on_reply_finished = on_us673_reply_finished,
        .on_restarted = on_us673_restarted,
        .multi_dialogue = on_multi_dialogue,
    };
    /* err 保存 US673 驱动及事件订阅结果。 */
    esp_err_t err = drv_us673_init(&cfg);

    /* 驱动初始化失败时释放音量互斥量。 */
    if (err != ESP_OK)
    {
        vSemaphoreDelete(s_volume_mutex);
        s_volume_mutex = NULL;
        joyinside_log_err(TAG, "Init failed: drv_us673_init returned %s", esp_err_to_name(err));
        return err;
    }

    /* 设置默认麦克风与回声消除增益。 */
    drv_us673_set_mic_aec_gain(SVC_AUDIO_DEFAULT_MIC_GAIN, SVC_AUDIO_DEFAULT_AEC_GAIN);
    err = app_event_subscribe(APP_EVT_VOLUME_CHANGED, on_volume_changed, NULL);

    /* 音量事件订阅失败时回收已经初始化的资源。 */
    if (err != ESP_OK)
    {
        drv_us673_deinit();
        vSemaphoreDelete(s_volume_mutex);
        s_volume_mutex = NULL;
        return err;
    }

    joyinside_log_info(TAG, "Init 'svc_audio': US673 up, prompt path ready");
    return ESP_OK;
}

/**
 * @brief 读取持久化音量并通过统一入口恢复，读取失败时使用默认值。
 *
 * @param[in] ctx 服务上下文，本服务未使用。
 * @return 音量设置结果。
 */
static esp_err_t svc_audio_start(void *ctx)
{
    (void)ctx;
    /* volume 保存启动时恢复的音量，读取失败时保留默认值。 */
    int volume = AUDIO_VOLUME_DEFAULT;
    (void)dev_info_get(KV_DEV_VOL, (char *)&volume, sizeof(volume));
    return svc_audio_set_volume(volume, NULL);
}

/**
 * @brief 释放 US673 驱动及音量互斥量。
 *
 * @param[in] ctx 服务上下文，本服务未使用。
 * @return 固定返回 ESP_OK。
 */
static esp_err_t svc_audio_deinit(void *ctx)
{
    (void)ctx;
    drv_us673_deinit();

    /* 音量互斥量存在时释放并清空句柄。 */
    if (s_volume_mutex != NULL)
    {
        vSemaphoreDelete(s_volume_mutex);
        s_volume_mutex = NULL;
    }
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
