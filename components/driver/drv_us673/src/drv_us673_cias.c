/*
 * drv_us673 CIAS 协议层:帧序列化/收发任务/命令分发/本地桥接/电源控制。
 * 本文件只读写 UART，并把合法协议帧转交对应语义模块。
 */

#include "drv_us673.h"

#include <stdio.h>
#include <stdarg.h>

#include "joyinside_log.h"
#include "esp_log.h" /* bridge_enter 关闭 ESP-IDF 日志，防止日志字节混入 CIAS 数据流 */
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "driver/uart.h"
#include "driver/gpio.h"

#include "app_mem.h"

/* 日志模块标签，用于标识 CIAS 协议层输出。 */
static const char *TAG = "us673_cias";

#define CIAS_STARTUP_QUERY_INTERVAL_MS 250  /* 启动版本查询重试间隔 */
#define CIAS_STARTUP_QUERY_COUNT       20   /* 启动版本查询最多重试次数 */

/* US673 本轮上电握手的唯一生命周期状态。 */
typedef enum
{
    CIAS_STARTUP_IDLE = 0,        /* 尚未开始本轮上电握手 */
    CIAS_STARTUP_WAITING,         /* 已上电，等待0x050C */
    CIAS_STARTUP_TRANSPORT_READY, /* 已收到0x050C，等待0x0516 */
    CIAS_STARTUP_READY,           /* 本轮启动握手已完成 */
} cias_startup_state_t;

/* CIAS协议层独占帧解析、启动握手和链路静默。 */
static struct
{
    struct
    {
        uint8_t buf[CIAS_FRAME_BUF_LEN]; /* 当前正在组装的接收帧 */
        uint16_t index;                  /* 接收帧已写入字节数 */
        uint8_t state;                   /* 当前帧解析阶段 */
        cias_head_t header;              /* 已解析的当前帧头 */
    } parse;                              /* 当前 CIAS 接收帧的增量解析上下文 */
    volatile cias_startup_state_t startup_state; /* 本轮上电握手的唯一状态 */
} s_cias;

/* 强制复位期间的链路状态由恢复调用方写、cias_send/TX任务读取。
 * quiesced 是真正的发送门禁；parser_reset_pending 是发给唯一 RX 任务的同步请求。 */
static volatile bool s_link_quiesced;        /* 链路静默发送门禁 */
static volatile bool s_parser_reset_pending; /* RX 解析器复位请求 */

/**
 * @brief 判断命令是否允许在链路静默期发送
 *
 * @param cmd CIAS 命令字
 * @return true 表示允许发送，false 表示禁止发送
 */
static bool cias_recovery_command(uint16_t cmd);

/**
 * @brief 请求 RX 任务复位解析器并等待完成
 *
 * @param timeout_ms 最长等待毫秒数
 * @return true 表示复位完成，false 表示等待超时
 */
bool cias_parser_reset_sync(uint32_t timeout_ms)
{
    s_parser_reset_pending = true;
    /* 记录等待解析器复位的起始节拍。 */
    TickType_t start = xTaskGetTickCount();
    while (s_parser_reset_pending && xTaskGetTickCount() - start < pdMS_TO_TICKS(timeout_ms))
    {
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    return !s_parser_reset_pending;
}

/**
 * @brief 设置链路静默发送门禁
 *
 * @param quiesced true 表示仅允许恢复命令，false 表示放行普通命令
 * @return 无
 */
void cias_set_link_quiesced(bool quiesced)
{
    s_link_quiesced = quiesced;
}

/**
 * @brief 清空 CIAS 解析器和启动握手状态
 *
 * 同时撤销上次异常恢复可能遗留的静默和复位请求，避免重新初始化继承旧门禁。
 *
 * @param 无
 * @return 无
 */
void cias_runtime_reset(void)
{
    memset(&s_cias, 0, sizeof(s_cias));
    s_link_quiesced = false;
    s_parser_reset_pending = false;
}

/**
 * @brief 计算 CIAS 负载的 16 位累加校验和
 *
 * @param[in] data 待校验的负载数据
 * @param[in] data_len 负载字节数
 * @return 负载字节累加值的低 16 位
 */
static uint16_t cias_checksum(const uint8_t *data, uint16_t data_len)
{
    /* 保存负载字节的累计和值。 */
    uint32_t sum = 0;
    /* i 表示当前参与累加的负载字节下标。 */
    for (int i = 0; i < data_len; i++)
    {
        sum += data[i];
    }
    return (uint16_t)(sum & 0xFFFF);
}

/**
 * @brief 返回 CIAS 命令字对应的可读名称。
 * @param[in] cmd CIAS 命令字。
 * @return 静态中文命令说明；未知命令返回 <未知命令>。
 */
static const char *cias_command_name(uint16_t cmd)
{
    switch (cmd)
    {
    case BYLE_CODEC_WAKE_UP:
        return "<收到唤醒包>";
    case BYLE_CODEC_VAD_END:
        return "<语音活动结束>";
    case BYLE_CODEC_PCM_MIDDLE:
        return "<上行音频数据>";
    case BYLE_CODEC_PCM_FINISH:
        return "<上行音频结束>";
    case BYLE_CODEC_VAD_START:
        return "<语音活动开始>";
    case BYLE_CODEC_EXIT_WAKE_UP:
        return "<退出唤醒>";
    case BYLE_CODEC_SET_ENTER_WAKE_UP:
        return "<进入唤醒>";
    case BYLE_CODEC_SET_AUDIO_VOLUME:
        return "<设置音量>";
    case BYLE_CODEC_SET_VOLUME_MUTE_STATE:
        return "<扬声器静音状态>";
    case BYLE_CODEC_SET_AUDIO_START_RECORD:
        return "<开始录音>";
    case BYLE_CODEC_SET_AUDIO_STOP_RECORD:
        return "<停止录音>";
    case BYLE_CODEC_SET_ENC_TYPE:
        return "<设置编码格式>";
    case BYLE_CODEC_SET_DEC_TYPE:
        return "<设置解码格式>";
    case BYLE_CODEC_SEND_ASR_TIMEOUT:
        return "<本地识别超时>";
    case BYLE_CODEC_SET_WAKE_ENABLE:
        return "<设置唤醒开关>";
    case BYLE_CODEC_SET_MIC_AEC_GAIN:
        return "<设置麦克风增益>";
    case BYLE_CODEC_SET_VOLUME_CURVE:
        return "<设置音量曲线>";
    case BYLE_CODEC_SET_VAD_SENSITIVITY:
        return "<设置灵敏度>";
    case BYLE_CODEC_RECORD_PCM_DATA:
        return "<录音数据>";
    case BYLE_CODEC_NET_PLAY_START_CODEC:
        return "<开始播放>";
    case BYLE_CODEC_PLAY_DATA_GET:
        return "<请求播放数据>";
    case BYLE_CODEC_PLAY_DATA_RECV:
        return "<下发播放数据>";
    case BYLE_CODEC_PLAY_DATA_END:
        return "<播放数据结束>";
    case BYLE_CODEC_PLAY_TTS_END:
        return "<播放完成>";
    case BYLE_CODEC_INTERRUPT_TTS_PLAY:
        return "<中断播放>";
    case BYLE_CODEC_CIAS_SEND_KEY_WORD:
        return "<本地命令词>";
    case BYLE_CODEC_CIAS_OTA_START:
        return "<开始升级>";
    case BYLE_CODEC_OTA_DATA:
        return "<升级数据>";
    case BYLE_CODEC_CIAS_OTA_SUCCESS:
        return "<升级成功>";
    case BYLE_CODEC_CIAS_FACTORY_TEST_ENG_THR_SET:
        return "<芯片初始化上报>";
    case BYLE_CODEC_CIAS_OTA_FAIL:
        return "<升级失败>";
    case BYLE_CODEC_CIAS_OTA_CHECKSUM_ERROR:
        return "<升级校验失败>";
    case BYLE_CODEC_OTA_DATA_OK:
        return "<升级数据确认>";
    case BYLE_CODEC_CIAS_OTA_DATA_FINISH:
        return "<升级数据完成>";
    case BYLE_CODEC_CIAS_GET_VERSION:
        return "<固件版本>";
    case BYLE_CODEC_CIAS_AUDIO_SYS_READY:
        return "<音频系统就绪>";
    default:
        return "<未知命令>";
    }
}

/**
 * @brief 输出低频 CIAS 控制帧摘要
 *
 * @param[in] dir 帧方向文本
 * @param[in] cmd CIAS 命令字
 * @param[in] buf 负载数据；无负载时可为 NULL
 * @param[in] len 负载字节数
 * @return 无
 */
static void cias_log_frame(const char *dir, uint16_t cmd, const uint8_t *buf, int len)
{
    const char *name = cias_command_name(cmd); /* 当前低频命令的可读名称。 */
    /* 负载长度为正且缓冲区有效时，输出负载摘要。 */
    if (len > 0 && buf)
    {
        /* 保存最多 32 字节负载的十六进制文本。 */
        char hex[128] =
        {
            0
        };
        /* 限制参与日志格式化的负载字节数。 */
        int copy = len < 32 ? len : 32;
        /* i 表示当前格式化的负载字节下标。 */
        for (int i = 0; i < copy; i++)
        {
            snprintf(hex + i * 3, sizeof(hex) - i * 3, "%02X ", buf[i]);
        }
        joyinside_log_info(TAG, "%s cmd=0x%04X %s len=%d data=%s", dir, cmd, name, len, hex);
    }
    /* 无有效负载时，仅输出帧方向、命令字、名称和长度。 */
    else
    {
        joyinside_log_info(TAG, "%s cmd=0x%04X %s len=%d", dir, cmd, name, len);
    }
}

/**
 * @brief 组装 CIAS 帧并排入统一发送队列
 *
 * 播放命令自动绑定所有者代次；特殊调用可通过选项指定 OTA 许可、固定代次和等待时间。
 *
 * @param[in] cmd CIAS 命令字
 * @param[in] fill 帧头填充字段
 * @param[in] len 负载字节数
 * @param[in] buf 负载数据；零长度时可为 NULL
 * @param[in] options 发送选项；NULL 表示普通非阻塞发送
 * @return true 表示成功排队，false 表示发送条件不满足或队列已满
 */
bool cias_send(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf, const cias_send_options_t *options)
{
    /* 标记当前帧是否允许在 OTA 期间发送。 */
    bool ota_allowed = options && options->ota_allowed;
    /* 指定发送队列可等待的系统节拍数。 */
    TickType_t wait_ticks = options ? options->wait_ticks : 0;

    /* 驱动未运行，或桥接占用，或发送队列缺失，或链路静默且命令不在恢复白名单时，拒绝发送。 */
    if (!us673_running() || s_bridge_active || !s_cias_res.tx_queue || (s_link_quiesced && !cias_recovery_command(cmd)))
    {
        return false;
    }
    /* OTA 正在运行且当前帧未获 OTA 发送许可时，拒绝发送。 */
    if (drv_us673_is_ota_running() && !ota_allowed)
    {
        return false;
    }
    /* 负载长度为负、超过协议上限，或正长度负载缺少缓冲区时，拒绝无效帧。 */
    if (len < 0 || len > CIAS_MAX_DATA_LEN || (len > 0 && !buf))
    {
        joyinside_log_warn(TAG, "TX reject invalid frame cmd=0x%04X len=%d", cmd, len);
        return false;
    }

    /* 保存完整 CIAS 帧的字节数。 */
    int total_len = sizeof(cias_head_t) + len;
    /* 保存待排队发送的 CIAS 帧及其发送元数据。 */
    cias_tx_frame_t pkt =
    {
        0
    };
    /* 指向待发送帧内的 CIAS 帧头。 */
    cias_head_t *head = (cias_head_t *)pkt.frame;
    head->magic = CIAS_STANDARD_MAGIC;
    head->type = cmd;
    head->len = len;
    head->version = 0x01;
    head->fill_data = fill;
    /* 存在负载时，将负载复制到帧尾并计算校验和。 */
    if (len > 0)
    {
        memcpy(pkt.frame + sizeof(cias_head_t), buf, len);
        head->checksum = cias_checksum(buf, len);
    }
    pkt.total_len = total_len;
    pkt.ota_allowed = ota_allowed;
    /* 命令是播放启动、中断、数据或结束帧中的任一种时，绑定播放所有者代次。 */
    if (cmd == BYLE_CODEC_NET_PLAY_START_CODEC || cmd == BYLE_CODEC_INTERRUPT_TTS_PLAY ||
        cmd == BYLE_CODEC_PLAY_DATA_RECV || cmd == BYLE_CODEC_PLAY_DATA_END)
    {
        pkt.owner_guarded = true;
        pkt.owner_gen = (options && options->owner_fixed) ? options->owner_gen : play_owner_generation();
    }

    /* 默认非阻塞:可重发的播放/OTA 数据由对端重新请求;一次性控制帧传
       wait_ticks 等待队列容量。 */
    if (xQueueSend(s_cias_res.tx_queue, &pkt, wait_ticks) != pdTRUE)
    {
        joyinside_log_warn(TAG, "TX queue full, dropped frame cmd=0x%04X", cmd);
        return false;
    }
    return true;
}

/**
 * @brief 将上层原始命令映射为 CIAS 帧并排队发送
 *
 * @param[in] cmd CIAS 命令字
 * @param[in] data 负载数据；零长度时可为 NULL
 * @param[in] len 负载字节数
 * @return 无
 */
void drv_us673_cias_send_raw(uint16_t cmd, const uint8_t *data, uint16_t len)
{
    /* 保存依据命令字生成的 OTA 发送许可。 */
    cias_send_options_t options =
    {
        .ota_allowed = (cmd & 0xFF00) == 0x0500,
    };
    (void)cias_send(cmd, DEF_FILL, len, data, &options);
}

/* ── US673 本地刷写桥接（透传）────────────────────────────────────────────── */

/**
 * @brief 保存 US673 到主机的桥接数据接收回调
 *
 * @param[in] cb 主机接收回调；NULL 表示清除回调
 * @return 无
 */
void drv_us673_set_bridge_host_sink(drv_us673_host_sink_cb_t cb)
{
    /* 保存桥接数据的主机接收回调。 */
    s_bridge_host_sink = cb;
}

/**
 * @brief 查询 UART2 是否由本地刷写桥接独占
 *
 * @param 无
 * @return true 表示桥接已激活，false 表示 CIAS 正常使用 UART2
 */
bool drv_us673_bridge_active(void)
{
    /* 返回当前桥接透传状态。 */
    return s_bridge_active;
}

/**
 * @brief 丢弃桥接期间的 ESP-IDF 格式化日志
 *
 * @param[in] fmt 日志格式字符串
 * @param[in] ap 日志可变参数列表
 * @return 固定返回 0，表示未输出任何字符
 */
static int bridge_silent_vprintf(const char *fmt, va_list ap)
{
    /* 丢弃桥接期间的全部 ESP 日志输出。 */
    (void)fmt;
    (void)ap;
    return 0;
}

/**
 * @brief 在互斥门禁内进入原始桥接模式
 *
 * 进入时关闭日志并清除旧 CIAS 待发帧。
 *
 * @param 无
 * @return 无
 */
void drv_us673_bridge_enter(void)
{
    /* 发送互斥锁不存在时，无法安全进入桥接。 */
    if (!s_cias_res.tx_mutex)
    {
        return;
    }
    xSemaphoreTake(s_cias_res.tx_mutex, portMAX_DELAY);
    /* 桥接已占用，或 OTA 正在运行，或其它切换未结束，或录音测试已预约时，拒绝桥接。 */
    if (s_bridge_active || drv_us673_is_ota_running() || us673_transitioning() || drv_us673_record_reserved())
    {
        xSemaphoreGive(s_cias_res.tx_mutex);
        return;
    }
    /* 关闭日志并初始化桥接状态，保持 UART 字节流纯净。 */
    esp_log_level_set("*", ESP_LOG_NONE);
    esp_log_set_vprintf(bridge_silent_vprintf);
    s_bridge_last_us = esp_timer_get_time();
    s_bridge_exit_match = 0;
    s_bridge_active = true;
    /* TX 任务被互斥锁隔离时清空待发 CIAS 帧。 */
    if (s_cias_res.tx_queue)
    {
        xQueueReset(s_cias_res.tx_queue);
    }
    xSemaphoreGive(s_cias_res.tx_mutex);
}

/**
 * @brief 将主机原始字节写入 UART2，并跨分片识别退出魔数
 *
 * @param[in] data 待透传的主机字节
 * @param[in] len 待透传字节数
 * @return 无
 */
void drv_us673_bridge_forward(const uint8_t *data, int len)
{
    /* 仅在桥接有效且存在数据时执行透传。 */
    if (!s_bridge_active || len <= 0)
    {
        return;
    }
    /* 跨分片匹配退出魔数，完整命中后重启。 */
    /* i 表示当前检查的桥接输入字节下标。 */
    for (int i = 0; i < len; i++)
    {
        /* 当前字节命中退出魔数的下一期待字节时，推进匹配长度。 */
        if (data[i] == BRIDGE_EXIT_MAGIC[s_bridge_exit_match])
        {
            /* 累计匹配长度达到完整退出魔数时，立即重启设备。 */
            if (++s_bridge_exit_match >= sizeof(BRIDGE_EXIT_MAGIC))
            {
                esp_restart();
            }
        }
        /* 当前字节未命中下一期待字节时，仅按首字节重新建立匹配。 */
        else
        {
            s_bridge_exit_match = (data[i] == BRIDGE_EXIT_MAGIC[0]) ? 1 : 0;
        }
    }
    /* 将原始数据写入 UART，并刷新桥接活动时间。 */
    uart_write_bytes(CIAS_UART_NUM, data, len);
    s_bridge_last_us = esp_timer_get_time();
}

/**
 * @brief 判断命令是否属于静默期恢复白名单
 *
 * @param cmd CIAS 命令字
 * @return true 表示允许发送，false 表示禁止发送
 */
static bool cias_recovery_command(uint16_t cmd)
{
    return cmd == BYLE_CODEC_CIAS_GET_VERSION || cmd == BYLE_CODEC_SET_DEC_TYPE || cmd == BYLE_CODEC_SET_ENC_TYPE ||
           cmd == BYLE_CODEC_EXIT_WAKE_UP || cmd == BYLE_CODEC_SET_WAKE_ENABLE;
}

/**
 * @brief 串行发送已排队的 CIAS 帧
 *
 * 出队后复核独占门禁、OTA 许可和播放所有者代次，再写入 UART2。
 *
 * @param[in] arg FreeRTOS 任务参数，本任务不使用
 * @return 无
 */
void cias_tx_task(void *arg)
{
    (void)arg;
    /* 保存当前从发送队列取出的 CIAS 帧。 */
    cias_tx_frame_t pkt;
    while (1)
    {
        /* 队列等待超时或取帧失败时，检查驱动是否已停止。 */
        if (xQueueReceive(s_cias_res.tx_queue, &pkt, pdMS_TO_TICKS(50)) != pdTRUE)
        {
            /* 驱动已停止时结束发送循环。 */
            if (!us673_running())
            {
                break;
            }
            continue;
        }
        /* 串行校验桥接、OTA 和所有者状态，丢弃已失效帧。 */
        xSemaphoreTake(s_cias_res.tx_mutex, portMAX_DELAY);
        /* 取锁后发现驱动已停止时，释放互斥锁并结束发送循环。 */
        if (!us673_running())
        {
            xSemaphoreGive(s_cias_res.tx_mutex);
            break;
        }
        /* 指向当前出队帧内的 CIAS 帧头。 */
        cias_head_t *h = (cias_head_t *)pkt.frame;
        /* owner_gen 为 volatile 单字,直接比对(引擎串行写,出队只读)。 */
        /* 桥接占用，或 OTA 禁止，或静默期命令不在恢复白名单，或播放所有者代次失效时，丢弃当前帧。 */
        if (s_bridge_active || (drv_us673_is_ota_running() && !pkt.ota_allowed) ||
            (s_link_quiesced && !cias_recovery_command(h->type)) ||
            (pkt.owner_guarded && pkt.owner_gen != play_owner_generation()))
        {
            xSemaphoreGive(s_cias_res.tx_mutex);
            continue;
        }
        /* 通过 UART 发出有效帧，数据类高频帧不打印日志。 */
        uart_write_bytes(CIAS_UART_NUM, pkt.frame, pkt.total_len);
        xSemaphoreGive(s_cias_res.tx_mutex);
        /* 当前帧既不是播放数据帧也不是 OTA 数据帧时，输出发送摘要。 */
        if (h->type != BYLE_CODEC_PLAY_DATA_RECV && h->type != BYLE_CODEC_OTA_DATA)
        {
            cias_log_frame("TX", h->type, pkt.frame + sizeof(cias_head_t), h->len);
        }
    }
    vTaskSuspend(NULL);
}

/**
 * @brief 等待 US673 本轮上电完成传输层及音频初始化
 *
 * US673 先以 0x050C 上报 CIAS 初始化完成，再通过 0x0516 版本应答完成握手。
 * 超时只返回失败，不主动断电，避免握手失败形成重启循环。
 *
 * @param 无
 * @return true 表示握手完成，false 表示同步对象无效或五秒内未完成
 */
static bool cias_wait_ready(void)
{
    /* 启动同步对象不存在时无法等待就绪应答。 */
    if (!s_cias_res.audio_ready_sem)
    {
        return false;
    }

    /* query_index 表示当前版本查询轮次。 */
    for (int query_index = 0; query_index < CIAS_STARTUP_QUERY_COUNT; query_index++)
    {
        /* 两类握手信号均已收到时，立即完成本轮等待。 */
        if (s_cias.startup_state == CIAS_STARTUP_READY)
        {
            joyinside_log_info(TAG, "US673 ready");
            return true;
        }

        (void)cias_send(BYLE_CODEC_CIAS_GET_VERSION, DEF_FILL, 0, NULL, NULL);
        (void)xSemaphoreTake(s_cias_res.audio_ready_sem, pdMS_TO_TICKS(CIAS_STARTUP_QUERY_INTERVAL_MS));
    }

    /* 最后一轮等待期间刚好完成握手时，仍按成功处理。 */
    if (s_cias.startup_state == CIAS_STARTUP_READY)
    {
        joyinside_log_info(TAG, "US673 ready");
        return true;
    }

    s_cias.startup_state = CIAS_STARTUP_IDLE;
    joyinside_log_warn(TAG, "US673 ready timeout after %u ms",
                       (unsigned)(CIAS_STARTUP_QUERY_INTERVAL_MS * CIAS_STARTUP_QUERY_COUNT));
    return false;
}

/**
 * @brief 等待 US673 就绪并排入默认配置
 *
 * @param strict true 表示握手或排队失败即返回失败，false 表示保持冷启动容错
 * @return true 表示配置帧均已排队，false 表示握手或排队失败
 */
static bool cias_config_after_ready_impl(bool strict)
{
    /* 最长等待五秒，以0x050C和0x0516共同确认初始化完成。 */
    bool ready = cias_wait_ready();
    /* 芯片未按时就绪且当前要求严格恢复时，直接返回失败。 */
    if (!ready && strict)
    {
        return false;
    }

    uint32_t dec = CIAS_DEC_TYPE_MP3; /* 默认解码类型 */
    /* 汇总全部配置帧的排队结果。 */
    bool configured = cias_send(BYLE_CODEC_SET_DEC_TYPE, DEF_FILL, 4, (uint8_t *)&dec, NULL);
    uint32_t enc = CIAS_ENC_TYPE_OPUS; /* 默认编码类型 */
    configured = cias_send(BYLE_CODEC_SET_ENC_TYPE, DEF_FILL, 4, (uint8_t *)&enc, NULL) && configured;
    configured = cias_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL, NULL) && configured;
    uint8_t wake = drv_us673_get_wake_enable() ? 1 : 0; /* 唤醒开关协议值 */
    configured = cias_send(BYLE_CODEC_SET_WAKE_ENABLE, DEF_FILL, 1, &wake, NULL) && configured;
    return configured;
}

/**
 * @brief 按冷启动容错规则恢复默认配置
 *
 * @param 无
 * @return 无
 */
void cias_config_after_ready(void)
{
    (void)cias_config_after_ready_impl(false);
}

/**
 * @brief 按严格规则恢复录音复位后的默认配置
 *
 * @param 无
 * @return true 表示握手和配置排队成功，false 表示恢复失败
 */
bool cias_recovery_config_after_ready(void)
{
    return cias_config_after_ready_impl(true);
}

/**
 * @brief 记录 US673 版本应答，并在0x050C已经到达后完成启动握手
 * @param[in] data 版本字符串负载；零长度时可为 NULL
 * @param[in] len 版本字符串负载长度
 * @return 无
 */
static void cias_handle_version_response(const uint8_t *data, uint16_t len)
{
    /* 版本帧包含负载时，将其复制为可打印字符串。 */
    if (len > 0)
    {
        /* 保存以空字符结尾的 US673 版本文本。 */
        char ver[64] =
        {
            0
        };
        /* 限制复制长度，为版本文本结尾保留空字符。 */
        int copy = len < (int)sizeof(ver) - 1 ? len : (int)sizeof(ver) - 1;
        memcpy(ver, data, copy);
        joyinside_log_info(TAG, "US673 version: %s", ver);
    }

    /* 尚未收到0x050C或握手已经完成时，本帧不改变启动状态。 */
    if (s_cias.startup_state != CIAS_STARTUP_TRANSPORT_READY)
    {
        return;
    }

    s_cias.startup_state = CIAS_STARTUP_READY;
    /* 已创建启动握手信号量时，通知等待方握手已完成。 */
    if (s_cias_res.audio_ready_sem)
    {
        xSemaphoreGive(s_cias_res.audio_ready_sem);
    }
}

/**
 * @brief 处理0x050C启动上报，并区分本轮上电和运行中重启
 * @param 无
 * @return 无
 */
static void cias_handle_boot_report(void)
{
    /* 本轮正在等待0x050C时，记录传输层完成。 */
    if (s_cias.startup_state == CIAS_STARTUP_WAITING)
    {
        s_cias.startup_state = CIAS_STARTUP_TRANSPORT_READY;
        /* 已创建启动握手信号量时，通知等待方重新检查状态。 */
        if (s_cias_res.audio_ready_sem)
        {
            xSemaphoreGive(s_cias_res.audio_ready_sem);
        }
        return;
    }

    /* 同一轮重复0x050C不表示再次重启。 */
    if (s_cias.startup_state == CIAS_STARTUP_TRANSPORT_READY)
    {
        return;
    }

    s_cias.startup_state = CIAS_STARTUP_IDLE;
    /* OTA独占期间只记录重启，不触发播放恢复。 */
    if (drv_us673_is_ota_running())
    {
        joyinside_log_warn(TAG, "US673 re-initialized during OTA");
        return;
    }

    us673_mark_restarted();
    joyinside_log_warn(TAG, "US673 re-initialized mid-session (unsolicited 0x050C): play engine state lost");
    /* 上层已注册重启回调时，传递重启事件。 */
    if (s_cb.on_restarted)
    {
        s_cb.on_restarted(s_cb.ctx);
    }
}

/* ── 命令处理 ────────────────────────────────────────────────────────────── */

/**
 * @brief 分发一帧已通过长度与校验和验证的 CIAS 命令
 *
 * @param[in] cmd CIAS 命令字
 * @param[in] fill 帧头填充字段
 * @param[in] data 负载数据；零长度时可为 NULL
 * @param[in] len 负载字节数
 * @return 无
 */
static void cias_command_handler(uint16_t cmd, uint32_t fill, const uint8_t *data, uint16_t len)
{
    /* 过滤高频数据帧后记录命令，并按类型分发处理；PCM中间帧、播放拉取、OTA数据确认和录音PCM帧每秒数十条，禁止逐帧打印。
     */
    if (cmd != BYLE_CODEC_PCM_MIDDLE && cmd != BYLE_CODEC_PLAY_DATA_GET && cmd != BYLE_CODEC_OTA_DATA_OK &&
        cmd != BYLE_CODEC_RECORD_PCM_DATA)
    {
        cias_log_frame("RX", cmd, data, len);
    }

    /* 阶段一：麦克风、唤醒和离线识别帧转交 mic 模块。 */
    switch (cmd)
    {
    case BYLE_CODEC_WAKE_UP:
        us673_mic_handle_wake(data, len);
        break;
    case BYLE_CODEC_VAD_START:
        us673_mic_handle_vad_start();
        break;
    case BYLE_CODEC_PCM_MIDDLE:
        us673_mic_handle_pcm(data, len);
        break;
    case BYLE_CODEC_PCM_FINISH:
    case BYLE_CODEC_VAD_END:
    case BYLE_CODEC_EXIT_WAKE_UP:
        /* 这些状态通知无需驱动侧动作。 */
        break;
    case BYLE_CODEC_SET_AUDIO_START_RECORD:
        /* 0x011A ACK：payload[0]=status，payload[1]=实际模式；短帧按失败值交给录音模块。 */
        us673_record_on_start_ack(len >= 1 ? data[0] : 1, len >= 2 ? data[1] : 0);
        break;
    case BYLE_CODEC_SET_AUDIO_STOP_RECORD:
        /* 0x011B ACK：payload[0]=status；短帧不得被视为成功停止。 */
        us673_record_on_stop_ack(len >= 1 ? data[0] : 1);
        break;
    case BYLE_CODEC_SET_VOLUME_MUTE_STATE:
        /* 0x0119 ACK：payload[0] 为 US673 当前静音标记。 */
        us673_speaker_on_mute_response(data, len);
        break;
    case BYLE_CODEC_RECORD_PCM_DATA:
        /* 0x0123：fill_data 为连续序号，payload 必须由录音模块校验为固定1024字节。 */
        us673_record_on_pcm(fill, data, len);
        break;
    case BYLE_CODEC_SEND_ASR_TIMEOUT:
        us673_mic_handle_asr_timeout();
        break;
    case BYLE_CODEC_CIAS_SEND_KEY_WORD:
        us673_mic_handle_keyword(data, len);
        break;
    /* 阶段二：播放拉取与结束确认只唤醒唯一播放 actor。 */
    case BYLE_CODEC_PLAY_DATA_GET:
        us673_play_on_get();
        break;
    case BYLE_CODEC_PLAY_TTS_END:
        us673_play_on_tts_end();
        break;
    /* 阶段三：启动握手帧唤醒等待者，并区分预期与运行中重启。 */
    case BYLE_CODEC_CIAS_GET_VERSION:
        cias_handle_version_response(data, len);
        break;
    case BYLE_CODEC_CIAS_FACTORY_TEST_ENG_THR_SET:
        cias_handle_boot_report();
        break;
    /* 阶段四：未被业务模块消费的 0x05xx 命令统一交给 OTA 回调。 */
    default:
        /* 命令位于 0x05xx OTA 命令域时，交给 OTA 模块处理。 */
        if ((cmd & 0xFF00) == 0x0500)
        {
            us673_ota_dispatch_frame(cmd, data, len);
        }
        break;
    }
}

/**
 * @brief 增量消费 UART 字节流并分发校验通过的完整帧
 *
 * @param[in] buf 本次收到的 UART 字节
 * @param[in] len 本次收到的字节数
 * @return 无
 */
static void cias_frame_feed(const uint8_t *buf, int len)
{
    /* 记录当前尚未消费的输入字节下标。 */
    int i = 0;
    while (i < len)
    {
        switch (s_cias.parse.state)
        {
        case PARSE_STATE_MAGIC:
            /* 搜索完整魔数，并保留可能的跨分片前缀。 */
            s_cias.parse.buf[s_cias.parse.index++] = buf[i++];
            /* 已积累四字节候选魔数时，检查是否完成同步。 */
            if (s_cias.parse.index == 4)
            {
                /* 保存 CIAS 魔数的小端字节序列，用于流内匹配。 */
                static const uint8_t magic_le[4] =
                {
                    0xA5, 0xA5, 0x5A, 0x5A
                };
                /* 四字节候选序列完整匹配魔数时，转入帧头解析。 */
                if (memcmp(s_cias.parse.buf, magic_le, 4) == 0)
                {
                    s_cias.parse.state = PARSE_STATE_HEADER;
                }
                /* 候选序列未匹配魔数时，保留可能跨分片的后缀。 */
                else
                {
                    /* 标记当前候选窗口是否保留了潜在魔数前缀。 */
                    bool found = false;
                    /* k 表示待尝试保留的候选后缀起始下标。 */
                    for (int k = 1; k < 4; k++)
                    {
                        /* 当前字节可能是魔数首字节之一时，保留该后缀。 */
                        if (s_cias.parse.buf[k] == 0xA5 || s_cias.parse.buf[k] == 0x5A)
                        {
                            /* 保存从当前下标到窗口末尾的候选前缀长度。 */
                            int new_len = 4 - k;
                            memmove(s_cias.parse.buf, &s_cias.parse.buf[k], new_len);
                            s_cias.parse.index = new_len;
                            found = true;
                            break;
                        }
                    }
                    /* 未找到可保留的候选前缀时，清空魔数匹配窗口。 */
                    if (!found)
                    {
                        s_cias.parse.index = 0;
                    }
                }
            }
            break;
        case PARSE_STATE_HEADER:
            /* 收齐帧头后校验长度，并选择直接分发或继续收负载。 */
            s_cias.parse.buf[s_cias.parse.index++] = buf[i++];
            /* 已累计完整帧头时解析头字段并校验负载长度。 */
            if (s_cias.parse.index == sizeof(cias_head_t))
            {
                memcpy(&s_cias.parse.header, s_cias.parse.buf, sizeof(cias_head_t));
                /* 声明的负载长度超过协议上限时，丢弃帧并重新搜索魔数。 */
                if (s_cias.parse.header.len > CIAS_MAX_DATA_LEN)
                {
                    joyinside_log_warn(TAG,
                                       "RX drop bad len=%u cmd=0x%04X, resync",
                                       s_cias.parse.header.len,
                                       s_cias.parse.header.type);
                    s_cias.parse.state = PARSE_STATE_MAGIC;
                    s_cias.parse.index = 0;
                }
                /* 负载长度合法且大于零时，转入负载接收状态。 */
                else if (s_cias.parse.header.len > 0)
                {
                    s_cias.parse.state = PARSE_STATE_DATA;
                }
                /* 合法零负载帧已完整时，直接分发并复位解析器。 */
                else
                {
                    cias_command_handler(s_cias.parse.header.type, s_cias.parse.header.fill_data, NULL, 0);
                    s_cias.parse.state = PARSE_STATE_MAGIC;
                    s_cias.parse.index = 0;
                }
            }
            break;
        case PARSE_STATE_DATA:
        {
            /* 保存当前帧头与负载的总字节数。 */
            int frame_total = sizeof(cias_head_t) + s_cias.parse.header.len;
            /* 保存当前帧尚需接收的字节数。 */
            int need = frame_total - s_cias.parse.index;
            /* 保存本次输入分片尚可消费的字节数。 */
            int avail = len - i;
            /* 保存本轮实际复制到帧缓冲的字节数。 */
            int take = need < avail ? need : avail;
            memcpy(s_cias.parse.buf + s_cias.parse.index, &buf[i], take);
            s_cias.parse.index += take;
            i += take;
            /* 当前帧已收齐时，校验负载并完成分发。 */
            if (s_cias.parse.index >= frame_total)
            {
                /* 指向当前帧缓冲中的负载起始位置。 */
                uint8_t *data_ptr = s_cias.parse.buf + sizeof(cias_head_t);
                /* 保存根据当前负载重新计算的校验和。 */
                uint16_t calc = cias_checksum(data_ptr, s_cias.parse.header.len);
                /* 计算值与帧头校验和一致时，分发合法帧。 */
                if (calc == s_cias.parse.header.checksum)
                {
                    cias_command_handler(
                        s_cias.parse.header.type, s_cias.parse.header.fill_data, data_ptr, s_cias.parse.header.len);
                }
                /* 计算值与帧头校验和不一致时，记录并丢弃损坏帧。 */
                else
                {
                    joyinside_log_warn(TAG,
                                       "RX drop checksum cmd=0x%04X len=%u calc=0x%04X hdr=0x%04X",
                                       s_cias.parse.header.type,
                                       s_cias.parse.header.len,
                                       calc,
                                       s_cias.parse.header.checksum);
                }
                s_cias.parse.state = PARSE_STATE_MAGIC;
                s_cias.parse.index = 0;
            }
            break;
        }
        }
    }
}

/**
 * @brief 接收 UART2 数据并在桥接透传与 CIAS 分帧路径间切换
 *
 * @param[in] arg FreeRTOS 任务参数，本任务不使用
 * @return 无
 */
void cias_rx_task(void *arg)
{
    (void)arg;
    /* 指向动态分配的 UART 接收缓冲区。 */
    uint8_t *rx_buf = app_mem_alloc(CIAS_UART_BUF_SIZE);
    /* 接收缓冲分配失败时，挂起并结束任务。 */
    if (!rx_buf)
    {
        joyinside_log_err(TAG, "RX task: OOM for rx buffer");
        vTaskSuspend(NULL);
        return;
    }
    /* 持续读取 UART；桥接模式透传，否则交给 CIAS 解析器。 */
    while (us673_running())
    {
        /* 保存本轮从 UART 环形缓冲读取的字节数。 */
        int len = uart_read_bytes(CIAS_UART_NUM, rx_buf, CIAS_UART_BUF_SIZE, pdMS_TO_TICKS(10));
        /* 收到复位请求时，丢弃本次读取并清空旧解析状态。 */
        if (s_parser_reset_pending)
        {
            memset(&s_cias.parse, 0, sizeof(s_cias.parse));
            s_cias.startup_state = CIAS_STARTUP_IDLE;
            s_parser_reset_pending = false;
            len = 0;
        }
        /* 桥接模式激活时，走原始字节透传和空闲超时路径。 */
        if (s_bridge_active)
        {
            /* 桥接时原样转发 UART2 数据，约 30 秒无字节活动则重启。 */
            if (len > 0)
            {
                /* 已注册主机接收回调时，将桥接数据交给主机。 */
                if (s_bridge_host_sink)
                {
                    s_bridge_host_sink(rx_buf, len);
                }
                s_bridge_last_us = esp_timer_get_time();
            }
            /* 本轮无数据且桥接空闲超过上限时，重启设备退出桥接。 */
            else if (esp_timer_get_time() - s_bridge_last_us > BRIDGE_IDLE_TIMEOUT_US)
            {
                esp_restart();
            }
            continue;
        }
        /* 非桥接模式收到有效字节时，交给 CIAS 增量解析器。 */
        if (len > 0)
        {
            cias_frame_feed(rx_buf, len);
        }
    }
    app_mem_free(rx_buf);
    vTaskSuspend(NULL);
}

/* ── 电源控制 ────────────────────────────────────────────────────────────── */

/**
 * @brief 配置 US673 电源控制 GPIO 为普通推挽输出
 *
 * @param 无
 * @return 无
 */
static void us673_power_gpio_init(void)
{
    /* 保存 US673 电源引脚的 GPIO 输出配置。 */
    gpio_config_t io_conf =
    {
        .pin_bit_mask = 1ULL << US673_POWER_PIN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
}

/**
 * @brief 解除 GPIO 保持并拉低电源脚，使 US673 上电
 *
 * @param 无
 * @return 无
 */
void drv_us673_power_on(void)
{
    /* 清除上一轮残留通知，确保本次只接受重新上电后的初始化信号。 */
    if (s_cias_res.audio_ready_sem)
    {
        while (xSemaphoreTake(s_cias_res.audio_ready_sem, 0) == pdTRUE)
        {
        }
    }
    s_cias.startup_state = CIAS_STARTUP_WAITING;

    /* 解除保持并拉低电源控制脚，开启 US673。 */
    gpio_hold_dis(US673_POWER_PIN);
    us673_power_gpio_init();
    gpio_set_level(US673_POWER_PIN, 0); /* 低电平开启 */
}

/**
 * @brief 拉高并锁存电源脚，使 US673 保持断电
 *
 * @param 无
 * @return 无
 */
void drv_us673_power_off(void)
{
    /* 拉高电源控制脚，并在深睡期间保持关机电平。 */
    us673_power_gpio_init();
    gpio_set_level(US673_POWER_PIN, 1); /* 高电平关闭 */
    gpio_hold_en(US673_POWER_PIN);
    gpio_deep_sleep_hold_en();
}
