/*
 * US673 普通麦克风与唤醒上行模块。
 *
 * 本模块处理正常业务模式下的唤醒、VAD、Opus 上行和离线命令词。CIAS 层只完成帧解析
 * 后调用这里的语义入口；本模块再依据 OTA、产测、对话模式和半双工播放门控决定是否
 * 转发给上层。录音调试使用独立 record 模块，不经过普通 Opus 队列。
 *
 * encode_queue 采用非阻塞写入，避免 UART RX 任务被云端消费速度反压；队列消费与清空
 * 通过公开接口完成。最近一次唤醒 RMS 是本模块唯一持有的可变业务状态。
 */
#include "drv_us673.h"

/* 日志输出使用的模块标签。 */
static const char *TAG = "us673_mic";

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "joyinside_log.h"

/* 普通麦克风上行模块保存的唤醒测量状态。 */
static struct
{
    volatile bool wake_rms_valid; /* 标记最近唤醒帧是否携带有效 RMS。 */
    float wake_rms;               /* 保存最近一次唤醒帧的能量值。 */
} s_mic;

/**
 * @brief 清空普通麦克风模块保存的唤醒测量值。
 *
 * @return 无返回值。
 */
void us673_mic_reset(void)
{
    memset(&s_mic, 0, sizeof(s_mic));
}

/**
 * @brief 将停止采集命令可靠排入普通 CIAS 发送队列。
 *
 * @return 命令无需发送或成功排队返回 true；发送条件不满足或排队失败返回 false。
 */
bool drv_us673_mic_stop(void)
{
    /*
     * 任一基础发送条件不满足时拒绝停止请求：
     * 1. US673 尚未运行；
     * 2. 桥接模式正在独占链路；
     * 3. CIAS 发送队列尚未创建。
     */
    if (!us673_running() || s_bridge_active || !s_cias_res.tx_queue)
    {
        return false;
    }

    /* OTA 流程正在接管链路时，由其负责发送最终的麦克风停止帧。 */
    if (drv_us673_is_ota_running())
    {
        return true;
    }

    /* CIAS 发送选项，限定停止命令等待入队的最长时间。 */
    cias_send_options_t options =
    {
        .wait_ticks = pdMS_TO_TICKS(50),
    };
    return cias_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL, &options);
}

/**
 * @brief 从上行编码队列读取一包 Opus，并按调用方容量截断复制。
 *
 * @param buf 接收编码数据的目标缓冲区。
 * @param buf_len 目标缓冲区可容纳的字节数。
 * @param timeout_ms 等待编码包的超时时间，单位为毫秒。
 * @return 实际复制的字节数；未收到编码包时返回 0。
 */
int drv_us673_recv_encode(uint8_t *buf, int buf_len, int timeout_ms)
{
    /* 从编码队列接收的单包数据。 */
    encode_packet_t pkt;

    /* 在指定超时时间内未收到编码包时，不向调用方写入数据。 */
    if (xQueueReceive(s_cias_res.encode_queue, &pkt, pdMS_TO_TICKS(timeout_ms)) != pdPASS)
    {
        return 0;
    }

    /* 实际复制长度，取编码包长度与调用方容量中的较小值。 */
    int copy_len = pkt.len > buf_len ? buf_len : pkt.len;
    memcpy(buf, pkt.data, copy_len);
    return copy_len;
}

/**
 * @brief 非阻塞排空尚未被云端消费的上行编码包。
 *
 * @return 无返回值。
 */
void drv_us673_encode_reset(void)
{
    /* 编码队列尚未创建时无需执行清空操作。 */
    if (!s_cias_res.encode_queue)
    {
        return;
    }

    /* 承接并丢弃队列中遗留编码包的临时变量。 */
    encode_packet_t pkt;

    /* 队列仍可立即取出编码包时持续排空，直到队列为空。 */
    while (xQueueReceive(s_cias_res.encode_queue, &pkt, 0) == pdPASS)
    {
    }
}

/**
 * @brief 读取最近一次唤醒帧携带的 RMS。
 *
 * @param rms 接收最近唤醒能量值的输出地址。
 * @return 输出地址有效且已有 RMS 时返回 true，否则返回 false。
 */
bool drv_us673_get_last_wake_rms(float *rms)
{
    /* 输出地址为空或最近唤醒帧未携带 RMS 时无法返回测量值。 */
    if (!rms || !s_mic.wake_rms_valid)
    {
        return false;
    }

    *rms = s_mic.wake_rms;
    return true;
}

/**
 * @brief 处理唤醒上报，执行模式门控、保存 RMS 并通知上层。
 *
 * @param data 唤醒帧附带的数据地址。
 * @param len 唤醒帧附带的数据长度。
 * @return 无返回值。
 */
void us673_mic_handle_wake(const uint8_t *data, uint16_t len)
{
    /* 产测音频流程已消费唤醒事件时，不再进入普通业务流程。 */
    if (factory_audio_handle_wake())
    {
        return;
    }

    /* OTA 正在进行时忽略普通唤醒事件，避免干扰升级链路。 */
    if (drv_us673_is_ota_running())
    {
        joyinside_log_warn(TAG, "OTA in progress, ignoring wake");
        return;
    }

    /* 普通唤醒功能被禁用时，立即通知 US673 退出唤醒状态。 */
    if (!drv_us673_get_wake_enable())
    {
        (void)cias_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL, NULL);
        return;
    }

    s_mic.wake_rms_valid = len == sizeof(float);

    /* 唤醒帧数据长度等于 float 大小时，将其保存为有效 RMS。 */
    if (s_mic.wake_rms_valid)
    {
        memcpy(&s_mic.wake_rms, data, sizeof(float));
    }

    us673_mark_wake_pending();

    /* 上层已注册唤醒回调时，通知其处理本次唤醒。 */
    if (s_cb.on_wake)
    {
        s_cb.on_wake(s_cb.ctx);
    }
}

/**
 * @brief 在新一轮 VAD 开始时丢弃上一轮遗留的编码音频。
 *
 * @return 无返回值。
 */
void us673_mic_handle_vad_start(void)
{
    drv_us673_encode_reset();
}

/**
 * @brief 处理普通 Opus 上行，按独占模式和半双工规则门控后非阻塞入队。
 *
 * @param data 待上行的 Opus 数据地址。
 * @param len 待上行的 Opus 数据长度。
 * @return 无返回值。
 */
void us673_mic_handle_pcm(const uint8_t *data, uint16_t len)
{
    /*
     * 任一条件成立时不进入普通 Opus 上行：
     * 1. OTA 正在独占通信链路；
     * 2. 产测音频流程已消费该数据；
     * 3. 数据长度超过单包编码缓冲区容量。
     */
    if (drv_us673_is_ota_running() || factory_audio_handle_pcm(data, len) ||
        len > ENCODE_DATA_MAX_LEN)
    {
        return;
    }

    /* 云端对话未激活时无需上行编码音频。 */
    if (!cb_chat_active())
    {
        return;
    }

    /* 非多轮对话模式且播放侧禁止上行时，按半双工规则丢弃音频。 */
    if (!drv_us673_is_multi_dialogue() && play_uplink_blocked())
    {
        return;
    }

    /* 非多轮对话模式且提示音正在播放时，避免将提示音回传云端。 */
    if (!drv_us673_is_multi_dialogue() && us673_prompt_active())
    {
        return;
    }

    /* 封装后提交给云端消费队列的单包编码数据。 */
    encode_packet_t pkt;
    pkt.len = len;
    memcpy(pkt.data, data, len);

    /* 编码包成功非阻塞入队且上层已注册就绪回调时，通知其消费。 */
    if (xQueueSend(s_cias_res.encode_queue, &pkt, 0) == pdPASS && s_cb.on_uplink_ready)
    {
        s_cb.on_uplink_ready(s_cb.ctx);
    }
}

/**
 * @brief 将离线识别窗口超时通知上层，OTA 期间静默丢弃。
 *
 * @return 无返回值。
 */
void us673_mic_handle_asr_timeout(void)
{
    /* OTA 未运行且上层已注册超时回调时，转发离线识别超时事件。 */
    if (!drv_us673_is_ota_running() && s_cb.on_offline_asr_timeout)
    {
        s_cb.on_offline_asr_timeout(s_cb.ctx);
    }
}

/**
 * @brief 校验并转发 US673 本地识别得到的 UTF-8 命令词。
 *
 * @param data 命令词 UTF-8 数据地址。
 * @param len 命令词数据长度。
 * @return 无返回值。
 */
void us673_mic_handle_keyword(const uint8_t *data, uint16_t len)
{
    /*
     * 任一条件成立时不转发离线命令词：
     * 1. OTA 正在独占通信链路；
     * 2. 上层未注册命令词回调；
     * 3. 命令词数据地址为空；
     * 4. 命令词数据长度为零。
     */
    if (drv_us673_is_ota_running() || !s_cb.on_offline_keyword || !data || len == 0)
    {
        return;
    }

    joyinside_log_info(TAG, "Offline keyword: %.*s", (int)len, (const char *)data);
    s_cb.on_offline_keyword(data, len, s_cb.ctx);
}
