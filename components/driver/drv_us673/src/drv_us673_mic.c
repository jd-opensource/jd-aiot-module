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

static const char *TAG = "us673_mic";

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "joyinside_log.h"

/* 普通麦克风上行模块独占最近唤醒能量。 */
static struct {
    volatile bool wake_rms_valid;    /* 最近唤醒帧是否携带RMS */
    float wake_rms;                  /* 最近唤醒能量 */
} s_mic;

/* 清空普通麦克风模块保存的唤醒测量值。 */
void us673_mic_reset(void)
{
    memset(&s_mic, 0, sizeof(s_mic));
}

/* 将停止采集命令可靠排入普通 CIAS 发送队列。 */
bool drv_us673_mic_stop(void)
{
    if (!us673_running() || s_bridge_active || !s_cias_res.tx_queue) {
        return false;
    }
    if (drv_us673_is_ota_running()) {
        return true;   /* OTA 接管流程已排入最终的麦克风停止帧 */
    }
    cias_send_options_t options = {
        .wait_ticks = pdMS_TO_TICKS(50),
    };
    return cias_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL, &options);
}

/* 从上行编码队列读取一包 Opus，并按调用方容量截断复制。 */
int drv_us673_recv_encode(uint8_t *buf, int buf_len, int timeout_ms)
{
    encode_packet_t pkt;
    if (xQueueReceive(s_cias_res.encode_queue, &pkt, pdMS_TO_TICKS(timeout_ms)) != pdPASS) {
        return 0;
    }
    int copy_len = pkt.len > buf_len ? buf_len : pkt.len;
    memcpy(buf, pkt.data, copy_len);
    return copy_len;
}

/* 非阻塞排空尚未被云端消费的上行编码包。 */
void drv_us673_encode_reset(void)
{
    if (!s_cias_res.encode_queue) {
        return;
    }
    encode_packet_t pkt;
    while (xQueueReceive(s_cias_res.encode_queue, &pkt, 0) == pdPASS) {
    }
}

/* 读取最近一次唤醒帧携带的 RMS；未上报时返回 false。 */
bool drv_us673_get_last_wake_rms(float *rms)
{
    if (!rms || !s_mic.wake_rms_valid) {
        return false;
    }
    *rms = s_mic.wake_rms;
    return true;
}

/* 处理唤醒上报：执行模式门控、保存 RMS 并通知上层。 */
void us673_mic_handle_wake(const uint8_t *data, uint16_t len)
{
    if (factory_audio_handle_wake()) {
        return;
    }
    if (drv_us673_is_ota_running()) {
        joyinside_log_warn(TAG, "OTA in progress, ignoring wake");
        return;
    }
    if (!drv_us673_get_wake_enable()) {
        (void)cias_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL, NULL);
        return;
    }

    s_mic.wake_rms_valid = len == sizeof(float);
    if (s_mic.wake_rms_valid) {
        memcpy(&s_mic.wake_rms, data, sizeof(float));
    }
    us673_mark_wake_pending();
    if (s_cb.on_wake) {
        s_cb.on_wake(s_cb.ctx);
    }
}

/* 新一轮 VAD 开始时丢弃上一轮遗留的编码音频。 */
void us673_mic_handle_vad_start(void)
{
    drv_us673_encode_reset();
}

/* 处理普通 Opus 上行：按独占模式和半双工规则门控后非阻塞入队。 */
void us673_mic_handle_pcm(const uint8_t *data, uint16_t len)
{
    if (drv_us673_is_ota_running() || factory_audio_handle_pcm(data, len) ||
        len > ENCODE_DATA_MAX_LEN) {
        return;
    }
    if (!cb_chat_active()) {
        return;
    }
    if (!drv_us673_is_multi_dialogue() && play_uplink_blocked()) {
        return;
    }
    if (!drv_us673_is_multi_dialogue() && us673_prompt_active()) {
        return;
    }

    encode_packet_t pkt;
    pkt.len = len;
    memcpy(pkt.data, data, len);
    if (xQueueSend(s_cias_res.encode_queue, &pkt, 0) == pdPASS && s_cb.on_uplink_ready) {
        s_cb.on_uplink_ready(s_cb.ctx);
    }
}

/* 将离线识别窗口超时通知上层；OTA 期间静默丢弃。 */
void us673_mic_handle_asr_timeout(void)
{
    if (!drv_us673_is_ota_running() && s_cb.on_offline_asr_timeout) {
        s_cb.on_offline_asr_timeout(s_cb.ctx);
    }
}

/* 校验并转发 US673 本地识别得到的 UTF-8 命令词。 */
void us673_mic_handle_keyword(const uint8_t *data, uint16_t len)
{
    if (drv_us673_is_ota_running() || !s_cb.on_offline_keyword || !data || len == 0) {
        return;
    }
    joyinside_log_info(TAG, "Offline keyword: %.*s", (int)len, (const char *)data);
    s_cb.on_offline_keyword(data, len, s_cb.ctx);
}
