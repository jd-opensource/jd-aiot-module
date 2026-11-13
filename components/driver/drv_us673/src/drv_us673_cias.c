/* ========================= US673 CIAS 协议层 框架卡 ==========================
 * 职责：只读写 UART2，把合法协议帧转给对应语义模块；本文件不做业务判断。
 *
 *   来源（入口 3）                 关键链路（本模块）                         去向（出口 5）
 * ① UART2 收到 ──► cias_rx_task ─┬─► cias_frame_feed ─► 找魔数/帧头/负载 ─► 校验和
 *                                │        └─► cias_command_handler ─┬─► mic/record/play ─► 各模块
 *                                │                                   └─► cias_dispatch_ota ─► OTA
 *                                └─► cias_bridge_pump ─[桥接中]─► 主机回调 ──► 主机
 * ② 各模块要发帧 ──► cias_send ─[检查]─► 组帧 ─► 发送队列 ─► cias_tx_task ──► UART2
 * ③ 电源控制 ─────► drv_us673_power_on / drv_us673_power_off ────────────────► 电源脚
 *
 * [前置条件] 发送要驱动运行中、未桥接、OTA 未运行或本帧有许可；静默期只许恢复白名单
 * 时序：0x050C 上电上报 → 0x0516 版本应答 → cias_wait_ready → 配置帧 → 正常收发
 * 文件职责：drv_us673_cias.c 分帧、组帧、收发任务、命令分发、桥接、电源
 * ========================================================================== */
#include "drv_us673.h"

#include <stdio.h>
#include <stdarg.h>

#include "joyinside_log.h"
/* 桥接期间要关掉 ESP-IDF 日志，避免日志字节混进 CIAS 数据流 */
#include "esp_log.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "driver/uart.h"
#include "driver/gpio.h"

#include "app_mem.h"

/* 日志模块标签，用于标识 CIAS 协议层输出。 */
static const char *TAG = "us673_cias";

/* 启动版本查询的重试间隔，单位毫秒。 */
#define CIAS_STARTUP_QUERY_INTERVAL_MS           250
/* 启动版本查询最多重试多少次，乘上间隔就是最长等待 5 秒。 */
#define CIAS_STARTUP_QUERY_COUNT                 20
/* 帧魔数的字节数。 */
#define CIAS_MAGIC_LEN                           4
/* 帧头协议版本号。 */
#define CIAS_HEAD_VERSION                        0x01
/* 发送任务取帧的轮询间隔，单位毫秒。 */
#define CIAS_TX_POLL_MS                          50
/* 接收任务读串口的轮询间隔，单位毫秒。 */
#define CIAS_RX_POLL_MS                          10
/* 等待解析器复位时每次让出 CPU 的时间，单位毫秒。 */
#define CIAS_PARSER_RESET_POLL_MS                1
/* 一帧日志最多打印多少字节负载，再多就截断。 */
#define CIAS_LOG_MAX_BYTES                       32

/* US673 本轮上电握手的状态。 */
typedef enum
{
    CIAS_STARTUP_IDLE = 0,                       /* 尚未开始本轮上电握手 */
    CIAS_STARTUP_WAITING,                        /* 已上电，等待 0x050C */
    CIAS_STARTUP_TRANSPORT_READY,                /* 已收到 0x050C，等待 0x0516 */
    CIAS_STARTUP_READY,                          /* 本轮启动握手已完成 */
} cias_startup_state_t;

/* 命令字到中文名称的对照项。 */
typedef struct
{
    uint16_t cmd;                                /* CIAS 命令字 */
    const char *name;                            /* 该命令的中文说明 */
} cias_cmd_name_t;

/* 帧魔数的字节序列，按小端顺序在字节流里匹配。 */
static const uint8_t k_cias_magic[CIAS_MAGIC_LEN] =
{
    0xA5, 0xA5, 0x5A, 0x5A
};

/* 命令字名称表；表里没有的命令统一显示 <未知命令>。 */
static const cias_cmd_name_t k_cias_cmd_names[] =
{
    { BYLE_CODEC_WAKE_UP,                       "<收到唤醒包>" },
    { BYLE_CODEC_VAD_END,                       "<语音活动结束>" },
    { BYLE_CODEC_PCM_MIDDLE,                    "<上行音频数据>" },
    { BYLE_CODEC_PCM_FINISH,                    "<上行音频结束>" },
    { BYLE_CODEC_VAD_START,                     "<语音活动开始>" },
    { BYLE_CODEC_EXIT_WAKE_UP,                  "<退出唤醒>" },
    { BYLE_CODEC_SET_ENTER_WAKE_UP,             "<进入唤醒>" },
    { BYLE_CODEC_SET_AUDIO_VOLUME,              "<设置音量>" },
    { BYLE_CODEC_SET_VOLUME_MUTE_STATE,         "<扬声器静音状态>" },
    { BYLE_CODEC_SET_AUDIO_START_RECORD,        "<开始录音>" },
    { BYLE_CODEC_SET_AUDIO_STOP_RECORD,         "<停止录音>" },
    { BYLE_CODEC_SET_ENC_TYPE,                  "<设置编码格式>" },
    { BYLE_CODEC_SET_DEC_TYPE,                  "<设置解码格式>" },
    { BYLE_CODEC_SEND_ASR_TIMEOUT,              "<本地识别超时>" },
    { BYLE_CODEC_SET_WAKE_ENABLE,               "<设置唤醒开关>" },
    { BYLE_CODEC_SET_MIC_AEC_GAIN,              "<设置麦克风增益>" },
    { BYLE_CODEC_SET_VOLUME_CURVE,              "<设置音量曲线>" },
    { BYLE_CODEC_SET_VAD_SENSITIVITY,           "<设置灵敏度>" },
    { BYLE_CODEC_RECORD_PCM_DATA,               "<录音数据>" },
    { BYLE_CODEC_NET_PLAY_START_CODEC,          "<开始播放>" },
    { BYLE_CODEC_PLAY_DATA_GET,                 "<请求播放数据>" },
    { BYLE_CODEC_PLAY_DATA_RECV,                "<下发播放数据>" },
    { BYLE_CODEC_PLAY_DATA_END,                 "<播放数据结束>" },
    { BYLE_CODEC_PLAY_TTS_END,                  "<播放完成>" },
    { BYLE_CODEC_INTERRUPT_TTS_PLAY,            "<中断播放>" },
    { BYLE_CODEC_CIAS_SEND_KEY_WORD,            "<本地命令词>" },
    { BYLE_CODEC_CIAS_OTA_START,                "<开始升级>" },
    { BYLE_CODEC_OTA_DATA,                      "<升级数据>" },
    { BYLE_CODEC_CIAS_OTA_SUCCESS,              "<升级成功>" },
    { BYLE_CODEC_CIAS_FACTORY_TEST_ENG_THR_SET, "<芯片初始化上报>" },
    { BYLE_CODEC_CIAS_OTA_FAIL,                 "<升级失败>" },
    { BYLE_CODEC_CIAS_OTA_CHECKSUM_ERROR,       "<升级校验失败>" },
    { BYLE_CODEC_OTA_DATA_OK,                   "<升级数据确认>" },
    { BYLE_CODEC_CIAS_OTA_DATA_FINISH,          "<升级数据完成>" },
    { BYLE_CODEC_CIAS_GET_VERSION,              "<固件版本>" },
    { BYLE_CODEC_CIAS_AUDIO_SYS_READY,          "<音频系统就绪>" },
};

/* CIAS 协议层独占帧解析、启动握手和链路静默。 */
static struct
{
    struct
    {
        uint8_t buf[CIAS_FRAME_BUF_LEN];         /* 当前正在组装的接收帧 */
        uint16_t index;                          /* 接收帧已写入字节数 */
        uint8_t state;                           /* 当前帧解析阶段 */
        cias_head_t header;                      /* 已解析的当前帧头 */
    } parse;                                     /* 当前 CIAS 接收帧的增量解析上下文 */
    volatile cias_startup_state_t startup_state; /* 本轮上电握手的状态 */
} s_cias;

/* 强制复位期间的链路状态由恢复调用方写、cias_send 和 TX 任务读取。
 * s_link_quiesced 决定哪些命令还能发；s_parser_reset_pending 是发给 RX 任务的复位请求。 */
static volatile bool s_link_quiesced;            /* true 表示链路静默，只允许恢复命令 */
static volatile bool s_parser_reset_pending;     /* true 表示请 RX 任务复位解析器 */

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

/* 查命令字对应的可读名称；表里没有就返回 <未知命令>。 */
static const char *cias_command_name(uint16_t cmd)
{
    for (size_t i = 0; i < sizeof(k_cias_cmd_names) / sizeof(k_cias_cmd_names[0]); i++)
    {
        /* 命中同一个命令字时，返回它的中文说明。 */
        if (k_cias_cmd_names[i].cmd == cmd)
        {
            return k_cias_cmd_names[i].name;
        }
    }
    return "<未知命令>";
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
        int copy = len < CIAS_LOG_MAX_BYTES ? len : CIAS_LOG_MAX_BYTES;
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
 * @brief 判断命令是否属于静默期恢复白名单
 *
 * @param cmd CIAS 命令字
 * @return true 表示允许发送，false 表示禁止发送
 */
static bool cias_recovery_command(uint16_t cmd)
{
    /* 版本查询和解码格式设置属于恢复命令。 */
    if (cmd == BYLE_CODEC_CIAS_GET_VERSION || cmd == BYLE_CODEC_SET_DEC_TYPE)
    {
        return true;
    }
    /* 编码格式设置和退出唤醒也属于恢复命令。 */
    if (cmd == BYLE_CODEC_SET_ENC_TYPE || cmd == BYLE_CODEC_EXIT_WAKE_UP)
    {
        return true;
    }
    return cmd == BYLE_CODEC_SET_WAKE_ENABLE;
}

/* 判断负载长度和缓冲区能不能组成一帧。 */
static bool cias_payload_valid(int len, const uint8_t *buf)
{
    /* 前置条件：长度为负或超过协议上限时，帧无效。 */
    if (len < 0 || len > DRV_US673_FEED_MAX_LEN)
    {
        return false;
    }
    /* 前置条件：声明有负载却没有缓冲区时，帧无效。 */
    return len == 0 || buf != NULL;
}

/* 判断命令是不是要绑定播放所有者代次的播放类帧。 */
static bool cias_is_play_frame(uint16_t cmd)
{
    /* 播放启动和中断播放属于播放类帧。 */
    if (cmd == BYLE_CODEC_NET_PLAY_START_CODEC || cmd == BYLE_CODEC_INTERRUPT_TTS_PLAY)
    {
        return true;
    }
    /* 播放数据下发和播放数据结束也是。 */
    return cmd == BYLE_CODEC_PLAY_DATA_RECV || cmd == BYLE_CODEC_PLAY_DATA_END;
}

/* 填好帧头；有负载时把负载接到帧尾并算出校验和。 */
static void cias_fill_header(cias_tx_frame_t *pkt, uint16_t cmd, uint32_t fill, int len,
                             const uint8_t *buf)
{
    cias_head_t *head = (cias_head_t *)pkt->frame; /* 待填的帧头 */

    head->magic = CIAS_STANDARD_MAGIC;
    head->type = cmd;
    head->len = len;
    head->version = CIAS_HEAD_VERSION;
    head->fill_data = fill;

    /* 有负载时把负载复制到帧尾，并算出负载校验和。 */
    if (len > 0)
    {
        memcpy(pkt->frame + sizeof(cias_head_t), buf, len);
        head->checksum = cias_checksum(buf, len);
    }
    pkt->total_len = sizeof(cias_head_t) + len;
}

/* 播放类命令绑定播放所有者代次，其它命令不绑。 */
static void cias_bind_owner(cias_tx_frame_t *pkt, uint16_t cmd, const cias_send_options_t *options)
{
    /* 前置条件：不是播放类命令时，不需要绑定代次。 */
    if (!cias_is_play_frame(cmd))
    {
        return;
    }
    pkt->owner_guarded = true;
    pkt->owner_gen = (options && options->owner_fixed) ? options->owner_gen
                                                       : play_owner_generation();
}

/* 检查这帧现在能不能发：驱动状态、桥接、静默期、OTA 和负载都得过关。 */
static bool cias_send_allowed(uint16_t cmd, int len, const uint8_t *buf,
                              const cias_send_options_t *options)
{
    /* 前置条件：驱动没运行、桥接占用或发送队列缺失时，不能发。 */
    if (!us673_running() || s_bridge_active || !s_cias_res.tx_queue)
    {
        return false;
    }
    /* 前置条件：静默期只允许恢复白名单命令通过。 */
    if (s_link_quiesced && !cias_recovery_command(cmd))
    {
        return false;
    }
    /* 前置条件：OTA 正在运行且这帧没拿到许可时，不能发。 */
    if (drv_us673_is_ota_running() && !(options && options->ota_allowed))
    {
        return false;
    }
    /* 前置条件：负载长度或缓冲区非法时，不能发。 */
    if (!cias_payload_valid(len, buf))
    {
        joyinside_log_warn(TAG, "TX reject invalid frame cmd=0x%04X len=%d", cmd, len);
        return false;
    }
    return true;
}

/**
 * @brief 组装 CIAS 帧并排入统一发送队列。
 *
 * 播放命令自动绑定所有者代次；特殊调用可以通过选项指定 OTA 许可、固定代次和等待时间。
 *
 * @param[in] cmd CIAS 命令字。
 * @param[in] fill 帧头填充字段。
 * @param[in] len 负载字节数。
 * @param[in] buf 负载数据；零长度时可以为 NULL。
 * @param[in] options 发送选项；NULL 表示普通非阻塞发送。
 * @return true 表示成功排队，false 表示发送条件不满足或队列已满。
 */
bool cias_send(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf,
               const cias_send_options_t *options)
{
    /* 前置条件：发送检查不过关时，拒绝发送。 */
    if (!cias_send_allowed(cmd, len, buf, options))
    {
        return false;
    }

    /* 第 1 步：组帧，播放类命令再绑定所有者代次。 */
    cias_tx_frame_t pkt =
    {
        0
    };

    cias_fill_header(&pkt, cmd, fill, len, buf);
    pkt.ota_allowed = options && options->ota_allowed;
    cias_bind_owner(&pkt, cmd, options);

    /* 第 2 步：入发送队列；一次性控制帧可以等队列余量，数据帧不等待。 */
    if (xQueueSend(s_cias_res.tx_queue, &pkt, options ? options->wait_ticks : 0) != pdTRUE)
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
        vTaskDelay(pdMS_TO_TICKS(CIAS_PARSER_RESET_POLL_MS));
    }
    return !s_parser_reset_pending;
}

/**
 * @brief 设置链路静默发送开关
 *
 * @param quiesced true 表示只允许恢复命令，false 表示允许普通命令
 * @return 无
 */
void cias_set_link_quiesced(bool quiesced)
{
    s_link_quiesced = quiesced;
}

/**
 * @brief 清空 CIAS 解析器和启动握手状态
 *
 * 同时撤销上次异常恢复可能遗留的静默和复位请求，避免重新初始化继承旧的静默状态。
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
 * @brief 在互斥保护下进入原始桥接模式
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

/* 推进退出魔数匹配；完整命中时直接重启设备。 */
static void bridge_exit_magic_feed(uint8_t byte)
{
    /* 命中下一期待字节时推进匹配长度。 */
    if (byte == BRIDGE_EXIT_MAGIC[s_bridge_exit_match])
    {
        s_bridge_exit_match++;
        /* 匹配长度达到完整魔数时立即重启。 */
        if (s_bridge_exit_match >= sizeof(BRIDGE_EXIT_MAGIC))
        {
            esp_restart();
        }
        return;
    }
    /* 未命中时只按首字节重新建立匹配。 */
    s_bridge_exit_match = (byte == BRIDGE_EXIT_MAGIC[0]) ? 1 : 0;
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
    for (int i = 0; i < len; i++)
    {
        bridge_exit_magic_feed(data[i]);
    }
    /* 将原始数据写入 UART，并刷新桥接活动时间。 */
    uart_write_bytes(CIAS_UART_NUM, data, len);
    s_bridge_last_us = esp_timer_get_time();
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

/* 判断是不是每秒几十条的高频帧，这类帧不逐条打日志。 */
static bool cias_is_hot_frame(uint16_t cmd)
{
    /* 上行音频和播放拉取是最高频的两类帧。 */
    if (cmd == BYLE_CODEC_PCM_MIDDLE || cmd == BYLE_CODEC_PLAY_DATA_GET)
    {
        return true;
    }
    /* 升级数据确认和录音数据也是高频帧。 */
    return cmd == BYLE_CODEC_OTA_DATA_OK || cmd == BYLE_CODEC_RECORD_PCM_DATA;
}

/* 分发麦克风、唤醒和离线识别帧；认领了返回 true。 */
static bool cias_dispatch_mic(uint16_t cmd, const uint8_t *data, uint16_t len)
{
    switch (cmd)
    {
    case BYLE_CODEC_WAKE_UP:
        us673_mic_handle_wake(data, len);
        return true;
    case BYLE_CODEC_VAD_START:
        us673_mic_handle_vad_start();
        return true;
    case BYLE_CODEC_PCM_MIDDLE:
        us673_mic_handle_pcm(data, len);
        return true;
    case BYLE_CODEC_SEND_ASR_TIMEOUT:
        us673_mic_handle_asr_timeout();
        return true;
    case BYLE_CODEC_CIAS_SEND_KEY_WORD:
        us673_mic_handle_keyword(data, len);
        return true;
    /* 这几个只是状态通知，驱动侧不需要动作。 */
    case BYLE_CODEC_PCM_FINISH:
    case BYLE_CODEC_VAD_END:
    case BYLE_CODEC_EXIT_WAKE_UP:
        return true;
    default:
        return false;
    }
}

/* 分发录音启停 ACK、静音应答和录音 PCM；认领了返回 true。 */
static bool cias_dispatch_record(uint16_t cmd, uint32_t fill, const uint8_t *data, uint16_t len)
{
    switch (cmd)
    {
    case BYLE_CODEC_SET_AUDIO_START_RECORD:
        /* 0x011A ACK：payload[0] 是状态，payload[1] 是实际模式；短帧按失败值处理。 */
        us673_record_on_start_ack(len >= 1 ? data[0] : 1, len >= 2 ? data[1] : 0);
        return true;
    case BYLE_CODEC_SET_AUDIO_STOP_RECORD:
        /* 0x011B ACK：payload[0] 是状态；短帧不能算停止成功。 */
        us673_record_on_stop_ack(len >= 1 ? data[0] : 1);
        return true;
    case BYLE_CODEC_SET_VOLUME_MUTE_STATE:
        /* 0x0119 ACK：payload[0] 是 US673 当前的静音标记。 */
        us673_speaker_on_mute_response(data, len);
        return true;
    case BYLE_CODEC_RECORD_PCM_DATA:
        /* 0x0123：fill_data 是连续序号，负载由录音模块校验成固定 1024 字节。 */
        us673_record_on_pcm(fill, data, len);
        return true;
    default:
        return false;
    }
}

/* 分发播放拉取与结束确认；认领了返回 true。 */
static bool cias_dispatch_play(uint16_t cmd)
{
    switch (cmd)
    {
    case BYLE_CODEC_PLAY_DATA_GET:
        us673_play_on_get();
        return true;
    case BYLE_CODEC_PLAY_TTS_END:
        us673_play_on_tts_end();
        return true;
    default:
        return false;
    }
}

/* 分发启动握手帧；认领了返回 true。 */
static bool cias_dispatch_startup(uint16_t cmd, const uint8_t *data, uint16_t len)
{
    switch (cmd)
    {
    case BYLE_CODEC_CIAS_GET_VERSION:
        cias_handle_version_response(data, len);
        return true;
    case BYLE_CODEC_CIAS_FACTORY_TEST_ENG_THR_SET:
        cias_handle_boot_report();
        return true;
    default:
        return false;
    }
}

/* 把剩下的 0x05xx 协议帧交给 OTA 模块，其余命令不处理。 */
static void cias_dispatch_ota(uint16_t cmd, const uint8_t *data, uint16_t len)
{
    /* 前置条件：命令不在 0x05xx 域时，没有模块认领，直接丢掉。 */
    if ((cmd & 0xFF00) != 0x0500)
    {
        return;
    }
    us673_ota_dispatch_frame(cmd, data, len);
}

/* 分发一帧已通过长度与校验和验证的 CIAS 命令。 */
static void cias_command_handler(uint16_t cmd, uint32_t fill, const uint8_t *data, uint16_t len)
{
    /* 第 1 步：低频帧先记一条摘要，高频数据帧不逐帧打印。 */
    if (!cias_is_hot_frame(cmd))
    {
        cias_log_frame("RX", cmd, data, len);
    }

    /* 第 2 步：麦克风帧或录音帧认领时，分发结束。 */
    if (cias_dispatch_mic(cmd, data, len))
    {
        return;
    }
    if (cias_dispatch_record(cmd, fill, data, len))
    {
        return;
    }

    /* 第 3 步：播放帧或启动握手帧认领时，分发结束。 */
    if (cias_dispatch_play(cmd))
    {
        return;
    }
    if (cias_dispatch_startup(cmd, data, len))
    {
        return;
    }

    /* 第 4 步：剩下的 0x05xx 命令交给 OTA 模块。 */
    cias_dispatch_ota(cmd, data, len);
}

/* 四字节候选没命中魔数：保留可能是魔数前缀的后缀，否则清空窗口。 */
static void cias_parse_keep_suffix(void)
{
    /* 从第二字节起找第一个可能是魔数首字节的字节，从它开始保留。 */
    for (int k = 1; k < CIAS_MAGIC_LEN; k++)
    {
        /* 命中 0xA5 或 0x5A 时，把它到窗口末尾当作新的候选前缀。 */
        if (s_cias.parse.buf[k] == 0xA5 || s_cias.parse.buf[k] == 0x5A)
        {
            int keep = CIAS_MAGIC_LEN - k; /* 保留的候选前缀字节数 */
            memmove(s_cias.parse.buf, &s_cias.parse.buf[k], keep);
            s_cias.parse.index = keep;
            return;
        }
    }
    s_cias.parse.index = 0;
}

/* 找魔数阶段：逐字节攒候选魔数，凑满四字节后判断有没有同步上。 */
static void cias_parse_magic(const uint8_t *buf, int *pos)
{
    s_cias.parse.buf[s_cias.parse.index++] = buf[(*pos)++];

    /* 前置条件：候选窗口还没攒满四字节时，继续等下个字节。 */
    if (s_cias.parse.index != CIAS_MAGIC_LEN)
    {
        return;
    }

    /* 第 1 步：四字节完整命中魔数时，转入帧头解析。 */
    if (memcmp(s_cias.parse.buf, k_cias_magic, CIAS_MAGIC_LEN) == 0)
    {
        s_cias.parse.state = PARSE_STATE_HEADER;
        return;
    }

    /* 第 2 步：没命中魔数时，留下可能是前缀的后缀继续找。 */
    cias_parse_keep_suffix();
}

/* 帧头收齐后校验负载长度：非法就重新找魔数，合法就收负载或直接分发零负载帧。 */
static void cias_parse_header_done(void)
{
    /* 前置条件：声明的负载长度超过协议上限时，丢掉这帧并重新找魔数。 */
    if (s_cias.parse.header.len > DRV_US673_FEED_MAX_LEN)
    {
        joyinside_log_warn(TAG, "RX drop bad len=%u cmd=0x%04X, resync", s_cias.parse.header.len,
                           s_cias.parse.header.type);
        s_cias.parse.state = PARSE_STATE_MAGIC;
        s_cias.parse.index = 0;
        return;
    }

    /* 第 1 步：声明有负载时，转去收负载。 */
    if (s_cias.parse.header.len > 0)
    {
        s_cias.parse.state = PARSE_STATE_DATA;
        return;
    }

    /* 第 2 步：零负载帧已经完整，直接分发并复位解析器。 */
    cias_command_handler(s_cias.parse.header.type, s_cias.parse.header.fill_data, NULL, 0);
    s_cias.parse.state = PARSE_STATE_MAGIC;
    s_cias.parse.index = 0;
}

/* 找帧头阶段：逐字节收满帧头后解析头字段。 */
static void cias_parse_header(const uint8_t *buf, int *pos)
{
    s_cias.parse.buf[s_cias.parse.index++] = buf[(*pos)++];

    /* 前置条件：帧头还没收齐时，继续等下个字节。 */
    if (s_cias.parse.index != sizeof(cias_head_t))
    {
        return;
    }

    memcpy(&s_cias.parse.header, s_cias.parse.buf, sizeof(cias_head_t));
    cias_parse_header_done();
}

/* 整帧收齐后校验负载校验和，通过就分发，不通过就丢弃并重新找魔数。 */
static void cias_parse_frame_done(void)
{
    uint8_t *data_ptr = s_cias.parse.buf + sizeof(cias_head_t); /* 帧缓冲里的负载起始位置 */
    uint16_t calc = cias_checksum(data_ptr, s_cias.parse.header.len); /* 按负载重算的校验和 */

    /* 前置条件：重算值和帧头不一致时，这帧在传输中损坏。 */
    if (calc != s_cias.parse.header.checksum)
    {
        joyinside_log_warn(TAG, "RX drop checksum cmd=0x%04X len=%u calc=0x%04X hdr=0x%04X",
                           s_cias.parse.header.type, s_cias.parse.header.len, calc,
                           s_cias.parse.header.checksum);
    }
    else
    {
        cias_command_handler(s_cias.parse.header.type, s_cias.parse.header.fill_data, data_ptr,
                             s_cias.parse.header.len);
    }
    s_cias.parse.state = PARSE_STATE_MAGIC;
    s_cias.parse.index = 0;
}

/* 收负载阶段：把本次输入剩下的字节尽量填进帧缓冲，收齐后校验并分发。 */
static void cias_parse_data(const uint8_t *buf, int len, int *pos)
{
    int frame_total = sizeof(cias_head_t) + s_cias.parse.header.len; /* 帧头加负载的总字节数 */
    int need = frame_total - s_cias.parse.index;                     /* 这帧还差多少字节 */
    int avail = len - *pos;                                          /* 本次输入还剩多少字节 */
    int take = need < avail ? need : avail;                          /* 本轮实际复制多少字节 */

    memcpy(s_cias.parse.buf + s_cias.parse.index, &buf[*pos], take);
    s_cias.parse.index += take;
    *pos += take;

    /* 前置条件：帧还没收齐时，等下一批输入。 */
    if (s_cias.parse.index < frame_total)
    {
        return;
    }

    cias_parse_frame_done();
}

/* 增量消费 UART 字节流并分发校验通过的完整帧。 */
static void cias_frame_feed(const uint8_t *buf, int len)
{
    int pos = 0; /* 本次输入里还没消费的字节下标 */

    /* 一个阶段可能只消费一部分字节，循环到本次输入全部消费完。 */
    while (pos < len)
    {
        switch (s_cias.parse.state)
        {
        case PARSE_STATE_MAGIC:
            cias_parse_magic(buf, &pos);
            break;
        case PARSE_STATE_HEADER:
            cias_parse_header(buf, &pos);
            break;
        case PARSE_STATE_DATA:
            cias_parse_data(buf, len, &pos);
            break;
        }
    }
}

/* RX 任务里执行复位请求：清空解析器和启动握手状态。 */
static void cias_parse_reset_apply(void)
{
    memset(&s_cias.parse, 0, sizeof(s_cias.parse));
    s_cias.startup_state = CIAS_STARTUP_IDLE;
    s_parser_reset_pending = false;
}

/* 桥接期间把收到的字节转给主机；约 30 秒没有字节就重启退出桥接。 */
static void cias_bridge_pump(const uint8_t *rx_buf, int len)
{
    /* 第 1 步：收到字节时交给主机，并记住最近活动时间。 */
    if (len > 0)
    {
        /* 注册了主机接收回调才转发。 */
        if (s_bridge_host_sink)
        {
            s_bridge_host_sink(rx_buf, len);
        }
        s_bridge_last_us = esp_timer_get_time();
        return;
    }

    /* 第 2 步：本次没数据且空闲超过上限时，重启设备退出桥接。 */
    if (esp_timer_get_time() - s_bridge_last_us > BRIDGE_IDLE_TIMEOUT_US)
    {
        esp_restart();
    }
}

/* 判断出队的帧还能不能发：桥接、OTA、静默期和所有者代次任一失效就不能发。 */
static bool cias_tx_frame_is_valid(const cias_tx_frame_t *pkt)
{
    cias_head_t *head = (cias_head_t *)pkt->frame; /* 出队帧里的 CIAS 帧头 */

    /* 前置条件：桥接占用，或 OTA 进行中且这帧没拿到许可时，丢弃。 */
    if (s_bridge_active || (drv_us673_is_ota_running() && !pkt->ota_allowed))
    {
        return false;
    }
    /* 前置条件：静默期只有恢复白名单命令能发。 */
    if (s_link_quiesced && !cias_recovery_command(head->type))
    {
        return false;
    }
    /* 前置条件：绑了代次且代次已变时，这帧属于上一轮播放。 */
    return !pkt->owner_guarded || pkt->owner_gen == play_owner_generation();
}

/* 打印非数据类帧的发送摘要；数据类高频帧不逐条打印。 */
static void cias_tx_log_summary(const cias_tx_frame_t *pkt)
{
    const cias_head_t *head = (const cias_head_t *)pkt->frame; /* 已发出的帧头 */

    /* 前置条件：播放数据和 OTA 数据是高频帧，不打印。 */
    if (head->type == BYLE_CODEC_PLAY_DATA_RECV || head->type == BYLE_CODEC_OTA_DATA)
    {
        return;
    }
    cias_log_frame("TX", head->type, pkt->frame + sizeof(cias_head_t), head->len);
}

/* 等一帧 CIAS 发送消息；驱动已停时返回 false，任务应退出。 */
static bool cias_tx_wait_frame(cias_tx_frame_t *pkt)
{
    while (xQueueReceive(s_cias_res.tx_queue, pkt, pdMS_TO_TICKS(CIAS_TX_POLL_MS)) != pdTRUE)
    {
        /* 没取到帧时，驱动已停就通知任务退出。 */
        if (!us673_running())
        {
            return false;
        }
    }
    return true;
}

/* 发送一帧；返回 false 表示驱动已停，任务应退出。 */
static bool cias_tx_send_one(cias_tx_frame_t *pkt)
{
    /* 取锁后确认驱动还在，已停则退出任务。 */
    xSemaphoreTake(s_cias_res.tx_mutex, portMAX_DELAY);
    if (!us673_running())
    {
        xSemaphoreGive(s_cias_res.tx_mutex);
        return false;
    }
    /* 无效帧只丢这一帧，任务继续。 */
    if (!cias_tx_frame_is_valid(pkt))
    {
        xSemaphoreGive(s_cias_res.tx_mutex);
        return true;
    }
    /* 有效帧写 UART，放开锁后再打日志。 */
    uart_write_bytes(CIAS_UART_NUM, pkt->frame, pkt->total_len);
    xSemaphoreGive(s_cias_res.tx_mutex);
    cias_tx_log_summary(pkt);
    return true;
}

/**
 * @brief 串行发送已排队的 CIAS 帧。
 * @param arg FreeRTOS 任务参数，本任务不使用。
 * @return 无。
 */
void cias_tx_task(void *arg)
{
    (void)arg;
    cias_tx_frame_t pkt; /* 当前从发送队列取出的 CIAS 帧 */

    while (cias_tx_wait_frame(&pkt))
    {
        /* 驱动已停时退出任务，否则继续发下一帧。 */
        if (!cias_tx_send_one(&pkt))
        {
            break;
        }
    }
    vTaskSuspend(NULL);
}

/**
 * @brief 接收 UART2 数据并在桥接透传与 CIAS 分帧路径间切换。
 * @param arg FreeRTOS 任务参数，本任务不使用。
 * @return 无。
 */
void cias_rx_task(void *arg)
{
    (void)arg;
    uint8_t *rx_buf = app_mem_alloc(CIAS_UART_BUF_SIZE); /* UART 接收缓冲区 */

    /* 前置条件：缓冲区没分配成功时，挂起任务并结束。 */
    if (!rx_buf)
    {
        joyinside_log_err(TAG, "RX task: OOM for rx buffer");
        vTaskSuspend(NULL);
        return;
    }

    /* 持续读串口：桥接时透传，其余交给 CIAS 分帧。 */
    while (us673_running())
    {
        int len = uart_read_bytes(CIAS_UART_NUM, rx_buf, CIAS_UART_BUF_SIZE,
                                  pdMS_TO_TICKS(CIAS_RX_POLL_MS));
        /* 第 1 步：有复位请求时，丢掉本次读取并清空旧解析状态。 */
        if (s_parser_reset_pending)
        {
            cias_parse_reset_apply();
            len = 0;
        }
        /* 第 2 步：桥接模式走原始字节透传。 */
        if (s_bridge_active)
        {
            cias_bridge_pump(rx_buf, len);
            continue;
        }
        /* 第 3 步：非桥接模式交给增量解析器。 */
        if (len > 0)
        {
            cias_frame_feed(rx_buf, len);
        }
    }

    app_mem_free(rx_buf);
    vTaskSuspend(NULL);
}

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
 * @brief 拉高电源脚并保持电平，使 US673 断电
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