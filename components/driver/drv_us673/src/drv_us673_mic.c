/*
 * US673 普通麦克风上行：唤醒上报、VAD、Opus 上行和本地命令词。
 *
 * CIAS 层只负责解析帧，是否转发给上层由本模块按 OTA、产测、对话模式和半双工播放逐个判断。
 * 上行队列写满就直接丢包，不等待云端消费，避免拖慢 UART RX 任务。录音调试使用独立的
 * record 模块，不经过普通 Opus 队列。
 */
#include "drv_us673.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "joyinside_log.h"

/* 日志标签。 */
static const char *TAG = "us673_mic";

/* 停止采集命令入队的最长等待时间，单位毫秒。 */
#define MIC_STOP_WAIT_MS          50

/* 普通麦克风上行模块保存的唤醒能量测量值。 */
static struct
{
    volatile bool wake_rms_valid; /* 最近唤醒帧是否携带有效 RMS */
    float wake_rms;               /* 最近一次唤醒帧的能量值 */
} s_mic;

/**
 * @brief 清空普通麦克风模块保存的唤醒能量测量值
 * @return 无
 */
void us673_mic_reset(void)
{
    memset(&s_mic, 0, sizeof(s_mic));
}

/**
 * @brief 读取最近一次唤醒帧携带的 RMS
 * @param[out] rms 接收最近唤醒能量值的地址
 * @return true 表示写出了有效值，false 表示地址为空或还没有测量值
 */
bool drv_us673_get_last_wake_rms(float *rms)
{
    /* 地址为空或最近唤醒帧没带 RMS 时没有值可给。 */
    if (!rms || !s_mic.wake_rms_valid)
    {
        return false;
    }

    *rms = s_mic.wake_rms;
    return true;
}

/**
 * @brief 丢弃还没被云端取走的上行编码包
 * @return 无
 */
void drv_us673_encode_reset(void)
{
    /* 编码队列还没创建时没有可丢的数据。 */
    if (!s_cias_res.encode_queue)
    {
        return;
    }

    encode_packet_t pkt; /* 承接并丢弃的编码包 */

    /* 队列里还能立即取出编码包就一直取，直到取空。 */
    while (xQueueReceive(s_cias_res.encode_queue, &pkt, 0) == pdPASS)
    {
    }
}

/**
 * @brief 从上行队列读一包 Opus，按调用方容量截断复制
 * @param[out] buf 接收编码数据的目标缓冲区
 * @param[in] buf_len 目标缓冲区可以放下的字节数
 * @param[in] timeout_ms 等待编码包的毫秒数
 * @return 实际复制的字节数，超时返回 0
 */
int drv_us673_recv_encode(uint8_t *buf, int buf_len, int timeout_ms)
{
    encode_packet_t pkt; /* 从队列取出的单包数据 */

    /* 超时内没拿到编码包时不向调用方写数据。 */
    if (xQueueReceive(s_cias_res.encode_queue, &pkt, pdMS_TO_TICKS(timeout_ms)) != pdPASS)
    {
        return 0;
    }

    int copy_len = pkt.len > buf_len ? buf_len : pkt.len; /* 实际复制长度取两者较小值 */
    memcpy(buf, pkt.data, copy_len);
    return copy_len;
}

/**
 * @brief 把停止采集命令排进普通 CIAS 发送队列
 * @return true 表示已排队，或 OTA 期间由 OTA 流程负责发送；false 表示当前发不了
 */
bool drv_us673_mic_stop(void)
{
    /* 驱动没运行、桥接占着链路或发送队列没建好时都不能发。 */
    if (!us673_running() || s_bridge_active || !s_cias_res.tx_queue)
    {
        return false;
    }

    /* OTA 流程自己会发最后的停止帧，这里不重复发。 */
    if (drv_us673_is_ota_running())
    {
        return true;
    }

    cias_send_options_t options =
    {
        .wait_ticks = pdMS_TO_TICKS(MIC_STOP_WAIT_MS), /* 队列满时最多等 50 毫秒 */
    };
    return cias_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL, &options);
}

/**
 * @brief 处理唤醒上报：模式检查、保存 RMS 并通知上层
 * @param[in] data 唤醒帧附带的数据地址
 * @param[in] len 唤醒帧附带的数据长度
 * @return 无
 */
void us673_mic_handle_wake(const uint8_t *data, uint16_t len)
{
    /* 产测音频流程已经消费唤醒事件时，不再走普通业务。 */
    if (factory_audio_handle_wake())
    {
        return;
    }

    /* OTA 期间忽略普通唤醒，避免干扰升级链路。 */
    if (drv_us673_is_ota_running())
    {
        joyinside_log_warn(TAG, "OTA in progress, ignoring wake");
        return;
    }

    /* 普通唤醒被关掉时，直接让 US673 退出唤醒状态。 */
    if (!drv_us673_get_wake_enable())
    {
        (void)cias_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL, NULL);
        return;
    }

    /* 帧数据正好一个 float 时，才把它记为最近一次唤醒能量。 */
    s_mic.wake_rms_valid = len == sizeof(float);
    if (s_mic.wake_rms_valid)
    {
        memcpy(&s_mic.wake_rms, data, sizeof(float));
    }

    us673_mark_wake_pending();

    /* 上层注册了唤醒回调才通知它处理本次唤醒。 */
    if (s_cb.on_wake)
    {
        s_cb.on_wake(s_cb.ctx);
    }
}

/**
 * @brief 新一轮 VAD 开始时丢掉上一轮遗留的编码音频
 * @return 无
 */
void us673_mic_handle_vad_start(void)
{
    drv_us673_encode_reset();
}

/* 本包是否要丢：OTA 独占、产测已消费或超过单包容量。 */
static bool mic_pcm_is_rejected(const uint8_t *data, uint16_t len)
{
    /* OTA 正在独占链路，本包不进普通上行。 */
    if (drv_us673_is_ota_running())
    {
        return true;
    }

    /* 产测音频流程已经消费本包，不再上云。 */
    if (factory_audio_handle_pcm(data, (int)len))
    {
        return true;
    }
    return len > ENCODE_DATA_MAX_LEN;
}

/* 半双工模式下播放占用或提示音正在播放时，上行要丢掉。 */
static bool mic_uplink_is_blocked(void)
{
    /* 多轮对话模式不做半双工限制。 */
    if (drv_us673_is_multi_dialogue())
    {
        return false;
    }

    /* 播放侧要求挡住上行时丢包。 */
    if (play_uplink_blocked())
    {
        return true;
    }
    return us673_prompt_active();
}

/* 把一包 Opus 非阻塞放进上行队列，入队成功才通知上层次来取。 */
static void mic_uplink_send(const uint8_t *data, uint16_t len)
{
    encode_packet_t pkt; /* 待入队的单包编码数据 */
    pkt.len = len;
    memcpy(pkt.data, data, len);

    /* 队列满时本包直接丢弃，不等队列腾位置。 */
    if (xQueueSend(s_cias_res.encode_queue, &pkt, 0) == pdPASS && s_cb.on_uplink_ready)
    {
        s_cb.on_uplink_ready(s_cb.ctx);
    }
}

/**
 * @brief 处理普通 Opus 上行：独占模式和半双工检查通过后非阻塞入队
 * @param[in] data 待上行的 Opus 数据地址
 * @param[in] len 待上行的 Opus 数据长度
 * @return 无
 */
void us673_mic_handle_pcm(const uint8_t *data, uint16_t len)
{
    /* 被 OTA、产测或长度上限拒绝的包直接丢弃。 */
    if (mic_pcm_is_rejected(data, len))
    {
        return;
    }

    /* 云端对话没激活时不需要上行音频。 */
    if (!cb_chat_active())
    {
        return;
    }

    /* 半双工模式下播放或提示音占着扬声器时丢弃，免得把提示音回传云端。 */
    if (mic_uplink_is_blocked())
    {
        return;
    }

    mic_uplink_send(data, len);
}

/**
 * @brief 把离线识别窗口超时通知上层，OTA 期间静默丢弃
 * @return 无
 */
void us673_mic_handle_asr_timeout(void)
{
    /* OTA 没在跑且上层注册了回调时，才转发离线识别超时。 */
    if (!drv_us673_is_ota_running() && s_cb.on_offline_asr_timeout)
    {
        s_cb.on_offline_asr_timeout(s_cb.ctx);
    }
}

/**
 * @brief 校验并转发 US673 本地识别出来的 UTF-8 命令词
 * @param[in] data 命令词 UTF-8 数据地址
 * @param[in] len 命令词数据长度
 * @return 无
 */
void us673_mic_handle_keyword(const uint8_t *data, uint16_t len)
{
    /* OTA 占着链路、上层没注册回调、地址为空或长度为 0 时都不转发。 */
    if (drv_us673_is_ota_running() || !s_cb.on_offline_keyword || !data || len == 0)
    {
        return;
    }

    joyinside_log_info(TAG, "Offline keyword: %.*s", (int)len, (const char *)data);
    s_cb.on_offline_keyword(data, len, s_cb.ctx);
}
