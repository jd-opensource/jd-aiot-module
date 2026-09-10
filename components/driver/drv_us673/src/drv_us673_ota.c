/*
 * US673 OTA 通道接管模块。
 *
 * 本模块只保存 OTA 是否正在运行以及 0x05xx 协议帧回调。进入 OTA 时，调用方必须已
 * 持有 CIAS TX 互斥锁；模块先清空普通待发帧，再排入关闭唤醒、停止麦克风和中断播放
 * 三个静默命令。只有三个命令全部成功入队后，OTA 才保持 running 状态。
 *
 * 固件分区选择、升级进度、重试和结果判定均属于上层 OTA 服务，不放入驱动层。
 */
#include "drv_us673.h"

#include "joyinside_log.h"
#include "driver/uart.h"

static const char *TAG = "us673_ota";

/* OTA模块独占通道状态和协议帧回调。 */
static struct {
    volatile bool running;            /* US673当前处于OTA静默阶段 */
    drv_us673_ota_frame_cb_t frame_cb; /* 上层OTA协议帧接收回调 */
    void *frame_ctx;                   /* OTA协议帧回调上下文 */
} s_ota;

/* 清除 OTA 运行门控；协议回调注册关系保持不变。 */
void us673_ota_reset(void)
{
    s_ota.running = false;
}

/* 在已持有 TX 锁的前提下清空旧帧并排入 OTA 静默控制序列。 */
esp_err_t us673_ota_takeover_locked(void)
{
    /* 阶段一：先建立 OTA 门控并丢弃所有尚未发送的普通帧。 */
    s_ota.running = true;
    xQueueReset(s_cias_res.tx_queue);
    /* 阶段二：等待 UART 中已取出的最后一帧发送完成，形成干净边界。 */
    esp_err_t err = uart_wait_tx_done(CIAS_UART_NUM, pdMS_TO_TICKS(100));
    if (err != ESP_OK) {
        s_ota.running = false;
        joyinside_log_err(TAG, "OTA 静默等待 UART 失败: %s", esp_err_to_name(err));
        return err;
    }

    /* 阶段三：依次关闭唤醒、停止采集并中断播放；任一失败即撤销接管。 */
    uint8_t disabled = 0;
    cias_send_options_t ota_options = {
        .ota_allowed = true,
    };
    cias_send_options_t mic_options = {
        .ota_allowed = true,
        .wait_ticks = pdMS_TO_TICKS(50),
    };
    bool wake_queued = cias_send(BYLE_CODEC_SET_WAKE_ENABLE, DEF_FILL, 1, &disabled, &ota_options);
    bool mic_queued = cias_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL, &mic_options);
    bool stop_queued = cias_send(BYLE_CODEC_INTERRUPT_TTS_PLAY, DEF_FILL, 0, NULL, &ota_options);
    if (!wake_queued || !mic_queued || !stop_queued) {
        xQueueReset(s_cias_res.tx_queue);
        s_ota.running = false;
        joyinside_log_err(TAG, "OTA 静默控制入队失败");
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* 解除 OTA 运行门控，并返回释放前是否确实处于 OTA。 */
bool us673_ota_release(void)
{
    bool was_running = s_ota.running;
    s_ota.running = false;
    return was_running;
}

/* 无锁查询 RX/TX 热路径使用的 OTA 运行门控。 */
bool drv_us673_is_ota_running(void)
{
    return s_ota.running;
}

/* 注册或注销上层 OTA 协议帧处理函数及其上下文。 */
void drv_us673_set_ota_frame_handler(drv_us673_ota_frame_cb_t cb, void *ctx)
{
    s_ota.frame_cb = cb;
    s_ota.frame_ctx = ctx;
}

/* 在 CIAS RX 上下文把 0x05xx 帧转交已注册的 OTA 状态机。 */
void us673_ota_dispatch_frame(uint16_t cmd, const uint8_t *data, uint16_t len)
{
    if (s_ota.frame_cb) {
        s_ota.frame_cb(cmd, data, len, s_ota.frame_ctx);
    }
}
