/*
 * US673 OTA 通道占用模块。
 *
 * 只保存 OTA 是否正在运行和 0x05xx 协议帧回调。进入 OTA 前调用方必须已持有 CIAS TX
 * 互斥锁；模块先清空待发帧，再依次排入关闭唤醒、停止麦克风、中断播放三条静默命令，
 * 三条都入队后 OTA 才保持运行。固件分区、升级进度、重试和结果判定属于上层 OTA 服务。
 */
#include "drv_us673.h"

#include "joyinside_log.h"
#include "driver/uart.h"

/* 日志标签。 */
static const char *TAG = "us673_ota";

/* 等 UART 发完最后一帧的最长时间，单位毫秒。 */
#define OTA_TX_DONE_WAIT_MS 100
/* 停止麦克风命令入队的最长等待时间，单位毫秒。 */
#define OTA_MIC_STOP_WAIT_MS 50

/* OTA 模块独占的通道状态和协议帧回调。 */
static struct
{
    volatile bool running;             /* US673 是否处于 OTA 静默阶段 */
    drv_us673_ota_frame_cb_t frame_cb; /* 上层 OTA 协议帧接收回调 */
    void *frame_ctx;                   /* OTA 协议帧回调上下文 */
} s_ota;

/**
 * @brief 清除 OTA 运行标记，保留协议回调注册关系
 * @return 无
 */
void us673_ota_reset(void)
{
    s_ota.running = false;
}

/**
 * @brief 查询 OTA 是否正在运行，供 RX/TX 热路径不加锁读取
 * @return true 表示 OTA 正在运行，false 表示没有在跑 OTA
 */
bool drv_us673_is_ota_running(void)
{
    return s_ota.running;
}

/**
 * @brief 解除 OTA 运行标记，让普通业务帧恢复发送
 * @return true 表示解除前正在 OTA，false 表示解除前没有在跑 OTA
 */
bool us673_ota_release(void)
{
    bool was_running = s_ota.running; /* 清除标记前的 OTA 运行状态 */
    s_ota.running = false;
    return was_running;
}

/* 排入关闭唤醒命令。 */
static bool ota_queue_wake_off(void)
{
    uint8_t disabled = 0; /* 关闭唤醒命令使用的禁用值 */
    cias_send_options_t options =
    {
        .ota_allowed = true, /* OTA 期间仍允许发送这条静默命令 */
    };
    return cias_send(BYLE_CODEC_SET_WAKE_ENABLE, DEF_FILL, 1, &disabled, &options);
}

/* 排入停止麦克风命令，队列满时只等 50 毫秒，避免拖住 OTA。 */
static bool ota_queue_mic_stop(void)
{
    cias_send_options_t options =
    {
        .ota_allowed = true,                               /* OTA 期间仍允许发送这条静默命令 */
        .wait_ticks = pdMS_TO_TICKS(OTA_MIC_STOP_WAIT_MS), /* 队列满时最多等 50 毫秒 */
    };
    return cias_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL, &options);
}

/* 排入中断播放命令。 */
static bool ota_queue_play_stop(void)
{
    cias_send_options_t options =
    {
        .ota_allowed = true, /* OTA 期间仍允许发送这条静默命令 */
    };
    return cias_send(BYLE_CODEC_INTERRUPT_TTS_PLAY, DEF_FILL, 0, NULL, &options);
}

/* 三条静默命令都尝试入队，再统一判定是否全部成功。 */
static bool ota_queue_silence_commands(void)
{
    bool wake_queued = ota_queue_wake_off();  /* 关闭唤醒命令是否入队 */
    bool mic_queued = ota_queue_mic_stop();   /* 停止麦克风命令是否入队 */
    bool stop_queued = ota_queue_play_stop(); /* 中断播放命令是否入队 */
    return wake_queued && mic_queued && stop_queued;
}

/* 等 UART 把已经取走的最后一帧发完，形成干净的静默边界。 */
static esp_err_t ota_wait_tx_idle(void)
{
    esp_err_t err = uart_wait_tx_done(CIAS_UART_NUM, pdMS_TO_TICKS(OTA_TX_DONE_WAIT_MS));

    /* UART 没有在时限内发完时记录具体错误码。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "OTA 静默等待 UART 失败: %s", esp_err_to_name(err));
    }
    return err;
}

/**
 * @brief 调用方持有 TX 锁时丢弃未发帧，并排入 OTA 静默控制序列
 * @return ESP_OK 表示已进入 OTA 静默；UART 等待错误或 ESP_FAIL 表示失败
 */
esp_err_t us673_ota_takeover_locked(void)
{
    /* 先立起 OTA 标记丢掉未发帧，再等 UART 发完最后一帧。 */
    s_ota.running = true;
    xQueueReset(s_cias_res.tx_queue);
    esp_err_t err = ota_wait_tx_idle(); /* 等 UART 发完最后一帧的结果 */

    /* 最后一帧没发完时撤销 OTA 标记，并返回 UART 给出的错误。 */
    if (err != ESP_OK)
    {
        s_ota.running = false;
        return err;
    }

    /* 三条静默命令有任一条没入队，就清掉队列并撤销本次 OTA。 */
    if (!ota_queue_silence_commands())
    {
        xQueueReset(s_cias_res.tx_queue);
        s_ota.running = false;
        joyinside_log_err(TAG, "OTA 静默控制入队失败");
        return ESP_FAIL;
    }
    return ESP_OK;
}

/**
 * @brief 注册或注销上层 OTA 协议帧处理函数
 * @param[in] cb OTA 帧回调，传 NULL 表示注销
 * @param[in] ctx 调用回调时透传的上层上下文
 * @return 无
 */
void drv_us673_set_ota_frame_handler(drv_us673_ota_frame_cb_t cb, void *ctx)
{
    s_ota.frame_cb = cb;
    s_ota.frame_ctx = ctx;
}

/**
 * @brief 在 CIAS RX 上下文中转交 0x05xx OTA 协议帧
 * @param[in] cmd OTA 协议命令字
 * @param[in] data OTA 协议帧负载地址
 * @param[in] len OTA 协议帧负载长度
 * @return 无
 */
void us673_ota_dispatch_frame(uint16_t cmd, const uint8_t *data, uint16_t len)
{
    /* 只有上层注册了回调，才转交当前协议帧。 */
    if (s_ota.frame_cb)
    {
        s_ota.frame_cb(cmd, data, len, s_ota.frame_ctx);
    }
}
