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

/* 当前模块的日志标签。 */
static const char *TAG = "us673_ota";

/* OTA 模块独占的通道状态和协议帧回调。 */
static struct
{
    volatile bool running;            /* US673 是否处于 OTA 静默阶段。 */
    drv_us673_ota_frame_cb_t frame_cb; /* 上层 OTA 协议帧接收回调。 */
    void *frame_ctx;                   /* OTA 协议帧回调上下文。 */
} s_ota;                               /* OTA 通道的模块级运行上下文。 */

/**
 * @brief 清除 OTA 运行门控，保留协议回调注册关系。
 *
 * @return 无。
 */
void us673_ota_reset(void)
{
    s_ota.running = false;
}

/**
 * @brief 在调用方已持有 TX 锁时清空旧帧，并排入 OTA 静默控制序列。
 *
 * @return ESP_OK 表示接管成功；UART 等待错误或 ESP_FAIL 表示接管失败。
 */
esp_err_t us673_ota_takeover_locked(void)
{
    /* 阶段一：先建立 OTA 门控并丢弃所有尚未发送的普通帧。 */
    s_ota.running = true;
    xQueueReset(s_cias_res.tx_queue);

    /* 等待 UART 已取出的最后一帧完成，形成干净边界；保存等待结果。 */
    esp_err_t err = uart_wait_tx_done(CIAS_UART_NUM, pdMS_TO_TICKS(100));

    /* UART 未正常完成发送时撤销 OTA 接管并返回具体错误。 */
    if (err != ESP_OK)
    {
        s_ota.running = false;
        joyinside_log_err(TAG, "OTA 静默等待 UART 失败: %s", esp_err_to_name(err));
        return err;
    }

    /* 关闭唤醒命令使用的禁用值。 */
    uint8_t disabled = 0;

    /* 允许静默控制命令在 OTA 门控期间发送的通用选项。 */
    cias_send_options_t ota_options =
    {
        .ota_allowed = true,
    };

    /* 允许停止麦克风命令在 OTA 期间发送，并限制其入队等待时间。 */
    cias_send_options_t mic_options =
    {
        .ota_allowed = true,
        .wait_ticks = pdMS_TO_TICKS(50),
    };

    /* 记录关闭唤醒命令是否成功入队。 */
    bool wake_queued = cias_send(BYLE_CODEC_SET_WAKE_ENABLE, DEF_FILL, 1, &disabled, &ota_options);
    /* 记录停止麦克风命令是否成功入队。 */
    bool mic_queued = cias_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL, &mic_options);
    /* 记录中断播放命令是否成功入队。 */
    bool stop_queued = cias_send(BYLE_CODEC_INTERRUPT_TTS_PLAY, DEF_FILL, 0, NULL, &ota_options);

    /* 任一静默命令入队失败时撤销接管：唤醒未关闭、麦克风未停止或播放未中断。 */
    if (!wake_queued || !mic_queued || !stop_queued)
    {
        xQueueReset(s_cias_res.tx_queue);
        s_ota.running = false;
        joyinside_log_err(TAG, "OTA 静默控制入队失败");
        return ESP_FAIL;
    }

    return ESP_OK;
}

/**
 * @brief 解除 OTA 运行门控。
 *
 * @return true 表示释放前正在 OTA；false 表示释放前未在 OTA。
 */
bool us673_ota_release(void)
{
    /* 保存清除门控前的 OTA 运行状态，供调用方判断。 */
    bool was_running = s_ota.running;
    s_ota.running = false;
    return was_running;
}

/**
 * @brief 无锁查询 RX/TX 热路径使用的 OTA 运行门控。
 *
 * @return true 表示 OTA 正在运行；false 表示 OTA 未运行。
 */
bool drv_us673_is_ota_running(void)
{
    return s_ota.running;
}

/**
 * @brief 注册或注销上层 OTA 协议帧处理函数及其上下文。
 *
 * @param cb OTA 帧回调；传入 NULL 表示注销。
 * @param ctx 调用回调时透传的上层上下文。
 * @return 无。
 */
void drv_us673_set_ota_frame_handler(drv_us673_ota_frame_cb_t cb, void *ctx)
{
    s_ota.frame_cb = cb;
    s_ota.frame_ctx = ctx;
}

/**
 * @brief 在 CIAS RX 上下文中转交 0x05xx OTA 协议帧。
 *
 * @param cmd OTA 协议命令字。
 * @param data OTA 协议帧负载地址。
 * @param len OTA 协议帧负载长度。
 * @return 无。
 */
void us673_ota_dispatch_frame(uint16_t cmd, const uint8_t *data, uint16_t len)
{
    /* 已注册上层 OTA 回调时才转交当前协议帧。 */
    if (s_ota.frame_cb)
    {
        s_ota.frame_cb(cmd, data, len, s_ota.frame_ctx);
    }
}
