#include "svc_audio.h"

#include <string.h>

#include "app_event.h"

#include "joyinside_log.h"

#include "drv_us673.h"
#include "drv_at_uart.h"
#include "at_uart_service.h"
#include "svc_dev_info.h"

/* 音频服务日志标签。 */
static const char *TAG = "svc_audio";

/* 默认麦克风增益。 */
#define SVC_AUDIO_DEFAULT_MIC_GAIN 10
/* 默认回声消除增益。 */
#define SVC_AUDIO_DEFAULT_AEC_GAIN 10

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
 * @brief 校验并限制音量后同步到 US673。
 *
 * @param[in] evt 携带目标音量的应用事件。
 * @param[in] ctx 事件订阅上下文，本回调未使用。
 *
 * @return 无。
 */
static void on_volume_changed(const app_event_t *evt, void *ctx)
{
    (void)ctx;

    /* vol 保存事件中的目标音量，并在发送前限制到有效范围。 */
    int vol = 0;
    /* payload 指向事件携带的音量数据。 */
    const void *payload = app_event_payload(evt);

    /* 事件数据无效：长度不等于音量变量大小，或载荷指针为空。 */
    if (evt->len != sizeof(vol) || payload == NULL)
    {
        joyinside_log_warn(TAG, "Volume changed: missing payload");
        return;
    }

    memcpy(&vol, payload, sizeof(vol));

    /* 音量低于下限时钳制为零。 */
    if (vol < 0)
    {
        vol = 0;
    }
    /* 音量高于设备上限时钳制为最大值。 */
    else if (vol > AUDIO_VOLUME_MAX)
    {
        vol = AUDIO_VOLUME_MAX;
    }

    drv_us673_set_volume((uint8_t)vol);
}

/* ── 工厂操作（注册到 svc_at_uart，在 AT 接收任务中运行）────────────── */

/**
 * @brief 转发工厂音频模式控制。
 *
 * @param[in] mode 工厂音频模式。
 * @param[in] ctx 工厂操作上下文，本操作未使用。
 *
 * @return 固定返回 0。
 */
static int factory_audio_op(int mode, void *ctx)
{
    (void)ctx;
    drv_us673_factory_audio(mode);
    return 0;
}

/**
 * @brief 转发工厂提示音播放请求。
 *
 * @param[in] uri 待播放提示音的资源标识。
 * @param[in] ctx 工厂操作上下文，本操作未使用。
 *
 * @return 播放请求成功返回 0，失败返回 1。
 */
static int play_prompt_op(const char *uri, void *ctx)
{
    (void)ctx;
    return drv_us673_play_prompt(uri) ? 0 : 1;
}

/**
 * @brief 启动 PC 与 US673 的原始数据透传。
 *
 * @param[in] ctx 工厂操作上下文，本操作未使用。
 *
 * @return 无。
 */
static void us673_passthrough_op(void *ctx)
{
    (void)ctx;
    drv_us673_bridge_enter();
}

/**
 * @brief 根据工厂命令切换单轮或多轮对话模式。
 *
 * @param[in] mode 对话模式，非零表示多轮对话。
 * @param[in] ctx 工厂操作上下文，本操作未使用。
 *
 * @return 无。
 */
static void set_dialogue_mode_op(int mode, void *ctx)
{
    (void)ctx;
    drv_us673_set_multi_dialogue(mode != 0);
}

/**
 * @brief 初始化 US673 并注册音频事件回调。
 *
 * @param[in] ctx 服务上下文，本服务未使用。
 *
 * @return 初始化成功返回 ESP_OK，驱动初始化失败时返回对应错误码。
 */
static esp_err_t svc_audio_init(void *ctx)
{
    (void)ctx;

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
    /* err 保存 US673 驱动初始化结果。 */
    esp_err_t err = drv_us673_init(&cfg);

    /* 驱动初始化失败时记录错误并终止服务初始化。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Init failed: drv_us673_init returned %s", esp_err_to_name(err));
        return err;
    }

    /* 设置默认麦克风与回声消除增益。 */
    drv_us673_set_mic_aec_gain(SVC_AUDIO_DEFAULT_MIC_GAIN, SVC_AUDIO_DEFAULT_AEC_GAIN);
    app_event_subscribe(APP_EVT_VOLUME_CHANGED, on_volume_changed, NULL);

    /* factory_ops 保存提供给 AT 服务的工厂音频操作入口。 */
    static const svc_at_uart_factory_ops_t factory_ops =
    {
        .factory_audio = factory_audio_op,
        .play_prompt = play_prompt_op,
        .us673_passthrough = us673_passthrough_op,
        .set_dialogue_mode = set_dialogue_mode_op,
    };
    svc_at_uart_set_factory_ops(&factory_ops, NULL);

    /* 建立 PC 与 US673 之间的双向原始数据通道。 */
    drv_at_uart_set_raw_passthrough(drv_us673_bridge_active, drv_us673_bridge_forward);
    drv_us673_set_bridge_host_sink(drv_at_uart_usj_write_raw);

    joyinside_log_info(TAG, "Init 'svc_audio': US673 up, prompt path ready");
    return ESP_OK;
}

/**
 * @brief 启动时通过统一事件路径恢复持久化音量。
 *
 * @param[in] ctx 服务上下文，本服务未使用。
 *
 * @return 固定返回 ESP_OK。
 */
static esp_err_t svc_audio_start(void *ctx)
{
    (void)ctx;

    /* vol 保存持久化音量，读取失败时保留默认值。 */
    int vol = AUDIO_VOLUME_DEFAULT;
    dev_info_get(KV_DEV_VOL, (char *)&vol, sizeof(vol));
    app_event_post_data(APP_EVT_VOLUME_CHANGED, &vol, sizeof(vol));
    return ESP_OK;
}

/**
 * @brief 释放 US673 驱动资源。
 *
 * @param[in] ctx 服务上下文，本服务未使用。
 *
 * @return 固定返回 ESP_OK。
 */
static esp_err_t svc_audio_deinit(void *ctx)
{
    (void)ctx;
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
