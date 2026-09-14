/*
 * drv_us673 CIAS 协议层:帧序列化/收发任务/命令分发/本地桥接/电源控制。
 * 本文件只读写 UART，并把合法协议帧转交对应语义模块。
 */

#include "drv_us673.h"

#include <stdio.h>
#include <stdarg.h>

#include "joyinside_log.h"
#include "esp_log.h"      /* bridge_enter 关闭 ESP-IDF 日志，防止日志字节混入 CIAS 数据流 */
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "driver/uart.h"
#include "driver/gpio.h"

#include "app_mem.h"

static const char *TAG = "us673_cias";

/* 魔数重同步告警的限流间隔；链路持续失步时每秒最多一条，累计计数不受限流影响。 */
#define CIAS_RESYNC_LOG_INTERVAL_MS 1000

/* CIAS协议层独占帧解析、启动握手和链路静默。 */
static struct {
    struct {
        uint8_t buf[CIAS_FRAME_BUF_LEN]; /* 当前正在组装的接收帧 */
        uint16_t index;                  /* 接收帧已写入字节数 */
        uint8_t state;                   /* 当前帧解析阶段 */
        cias_head_t header;              /* 已解析的当前帧头 */
    } parse;
    volatile bool version_query_pending; /* 启动版本查询尚未收到初始化上报 */
    uint32_t skip_run_bytes;             /* 本次魔数失步已丢弃字节数，重新对齐成功时清零 */
    uint32_t resync_bytes;               /* 魔数重同步累计丢弃字节数 */
    uint32_t resync_runs;                /* 魔数重同步累计次数 */
    uint32_t frame_drops;                /* 负载校验失败或长度非法而丢弃的帧数 */
    uint32_t resync_log_ms;              /* 最近一次重同步告警的毫秒时刻，用于限流 */
} s_cias;

/* 强制复位期间的链路状态由恢复调用方写、cias_send/TX任务读取。
 * quiesced 是真正的发送门禁；parser_reset_pending 是发给唯一 RX 任务的同步请求。 */
static volatile bool s_link_quiesced;        /* 链路静默发送门禁 */
static volatile bool s_parser_reset_pending; /* RX 解析器复位请求 */

/* UART 驱动事件队列句柄；装驱动后由 drv_us673_init 绑定。
 * 单独存放而非放进 s_cias：cias_runtime_reset 会整块清空 s_cias，句柄被清将导致排空静默失效。 */
static QueueHandle_t s_rx_event_queue;

/* 底层接收异常累计计数；仅用于定位丢字节发生在 UART 链路哪一侧，不参与协议判定。 */
static struct {
    uint32_t fifo_ovf;   /* RX FIFO 溢出次数：ISR 未及时搬走，驱动复位 FIFO 并直接丢字节 */
    uint32_t buf_full;   /* RX 环形缓冲写满次数：RX 任务未及时读取，数据被 ISR 暂存 */
    uint32_t frame_err;  /* 帧错误次数：停止位等帧格式异常，指向波特率偏差或线路质量 */
    uint32_t parity_err; /* 校验位错误次数：线路干扰 */
    uint32_t log_ms;     /* 最近一次异常告警的毫秒时刻，用于限流 */
    bool dirty;          /* 存在被限流抑制的未上报异常，待下次排空补报 */
} s_rx_fault;

/**
 * @brief 绑定或解绑 UART 驱动事件队列
 *
 * @param[in] event_queue 事件队列句柄；NULL 表示解绑
 * @return 无
 */
void cias_rx_event_attach(QueueHandle_t event_queue)
{
    s_rx_event_queue = event_queue;
}

/**
 * @brief 非阻塞排空 UART 事件队列，累计底层接收异常并按秒限流告警
 *
 * 数据类事件直接丢弃（数据本身已由 UART 驱动写入环形缓冲，读取不依赖本队列）；
 * 仅对 FIFO 溢出、环形缓冲写满、帧错误和校验错误计数，出现新增异常时限流打印累计值。
 *
 * @param 无
 * @return 无
 */
static void cias_rx_events_drain(void)
{
    /* 队列未绑定时无异常来源，直接返回。 */
    if (!s_rx_event_queue)
    {
        return;
    }
    uart_event_t evt;   /* 本次取出的 UART 事件 */
    bool fault = false; /* 本次排空是否出现新增底层接收异常 */
    /* 非阻塞取空全部积压事件，避免队列写满后异常事件被驱动丢弃。 */
    while (xQueueReceive(s_rx_event_queue, &evt, 0) == pdTRUE)
    {
        switch (evt.type)
        {
            case UART_FIFO_OVF:
                /* FIFO 溢出：驱动会复位 RX FIFO，字节直接消失，与魔数失步的字节级丢法吻合。 */
                s_rx_fault.fifo_ovf++;
                fault = true;
                break;
            case UART_BUFFER_FULL:
                /* 环形缓冲写满：RX 任务未及时读取，说明丢字节发生在任务侧而非 ISR 侧。 */
                s_rx_fault.buf_full++;
                fault = true;
                break;
            case UART_FRAME_ERR:
                /* 帧错误：停止位等帧格式异常，指向波特率偏差或线路质量。 */
                s_rx_fault.frame_err++;
                fault = true;
                break;
            case UART_PARITY_ERR:
                /* 校验位错误：线路干扰。 */
                s_rx_fault.parity_err++;
                fault = true;
                break;
            default:
                /* 其余为正常数据/断点等事件，数据已在环形缓冲中，无需处理。 */
                break;
        }
    }
    /* 本窗口既无新增异常也无待补报异常时保持静默，避免正常录音期间刷屏。 */
    if (!fault && !s_rx_fault.dirty)
    {
        return;
    }
    int64_t now_ms = esp_timer_get_time() / 1000;
    /* 异常集中出现时限流；累计计数不受限流影响，被抑制的异常置位 dirty 以保证后续补报。 */
    if (now_ms - s_rx_fault.log_ms < CIAS_RESYNC_LOG_INTERVAL_MS)
    {
        s_rx_fault.dirty = true;
        return;
    }
    s_rx_fault.dirty = false;
    s_rx_fault.log_ms = now_ms;
    joyinside_log_warn(TAG, "RX uart evt: fifo_ovf=%u buf_full=%u frame_err=%u parity_err=%u",
                       (unsigned)s_rx_fault.fifo_ovf, (unsigned)s_rx_fault.buf_full,
                       (unsigned)s_rx_fault.frame_err, (unsigned)s_rx_fault.parity_err);
}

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
    TickType_t start = xTaskGetTickCount(); /* 开始等待时刻 */
    while (s_parser_reset_pending &&
           xTaskGetTickCount() - start < pdMS_TO_TICKS(timeout_ms))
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

/* 清空 CIAS 解析器和启动握手状态；同时撤销上次异常恢复可能遗留的静默/复位请求，
 * 保证完整 deinit 后再次 init 不会继承旧链路门禁。 */
void cias_runtime_reset(void)
{
    memset(&s_cias, 0, sizeof(s_cias));
    s_link_quiesced = false;
    s_parser_reset_pending = false;
}

/* 计算 CIAS 负载使用的 16 位累加校验和。 */
static uint16_t cias_checksum(const uint8_t *data, uint16_t data_len)
{
    /* 累加负载字节并截取低 16 位作为校验值。 */
    uint32_t sum = 0;
    for (int i = 0; i < data_len; i++) {
        sum += data[i];
    }
    return (uint16_t)(sum & 0xFFFF);
}

/* 输出控制帧摘要；高频数据帧由调用方负责过滤。 */
static void cias_log_frame(const char *dir, uint16_t cmd, const uint8_t *buf, int len)
{
    /* 有负载时最多格式化前 32 字节，避免日志过长。 */
    if (len > 0 && buf) {
        char hex[128] = {0};
        int copy = len < 32 ? len : 32;
        for (int i = 0; i < copy; i++) {
            snprintf(hex + i * 3, sizeof(hex) - i * 3, "%02X ", buf[i]);
        }
        joyinside_log_info(TAG, "%s cmd=0x%04X len=%d data=%s", dir, cmd, len, hex);
    } else {
        joyinside_log_info(TAG, "%s cmd=0x%04X len=%d", dir, cmd, len);
    }
}

/* 统一 CIAS 发送。播放命令自动绑定所有者代次，默认使用当前代次；
 * options 为空时按普通非阻塞帧处理，特殊调用可指定 OTA 许可、固定代次和排队等待。 */
bool cias_send(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf,
               const cias_send_options_t *options)
{
    bool ota_allowed = options && options->ota_allowed;
    TickType_t wait_ticks = options ? options->wait_ticks : 0;

    /* 驱动未运行、桥接占用、发送队列缺失，或静默期命令不在白名单时，拒绝发送。 */
    if (!us673_running() ||
        s_bridge_active ||
        !s_cias_res.tx_queue ||
        (s_link_quiesced && !cias_recovery_command(cmd)))
    {
        return false;
    }
    if (drv_us673_is_ota_running() && !ota_allowed) {
        return false;
    }
    if (len < 0 || len > CIAS_MAX_DATA_LEN || (len > 0 && !buf)) {
        joyinside_log_warn(TAG, "TX reject invalid frame cmd=0x%04X len=%d", cmd, len);
        return false;
    }

    /* 组装 CIAS 帧头、负载及播放所有权信息。 */
    int total_len = sizeof(cias_head_t) + len;
    cias_tx_frame_t pkt = {0};
    cias_head_t *head = (cias_head_t *)pkt.frame;
    head->magic = CIAS_STANDARD_MAGIC;
    head->type = cmd;
    head->len = len;
    head->version = 0x01;
    head->fill_data = fill;
    if (len > 0) {
        memcpy(pkt.frame + sizeof(cias_head_t), buf, len);
        head->checksum = cias_checksum(buf, len);
    }
    pkt.total_len = total_len;
    pkt.ota_allowed = ota_allowed;
    if (cmd == BYLE_CODEC_NET_PLAY_START_CODEC ||
        cmd == BYLE_CODEC_INTERRUPT_TTS_PLAY ||
        cmd == BYLE_CODEC_PLAY_DATA_RECV ||
        cmd == BYLE_CODEC_PLAY_DATA_END) {
        pkt.owner_guarded = true;
        pkt.owner_gen = (options && options->owner_fixed) ?
                        options->owner_gen : play_owner_generation();
    }

    /* 默认非阻塞:可重发的播放/OTA 数据由对端重新请求;一次性控制帧传
       wait_ticks 等待队列容量。 */
    if (xQueueSend(s_cias_res.tx_queue, &pkt, wait_ticks) != pdTRUE) {
        joyinside_log_warn(TAG, "TX queue full, dropped frame cmd=0x%04X", cmd);
        return false;
    }
    return true;
}

/* 将上层原始命令映射为普通或 OTA CIAS 帧并排队发送。 */
void drv_us673_cias_send_raw(uint16_t cmd, const uint8_t *data, uint16_t len)
{
    /* 按命令字识别 OTA 帧并转入统一发送路径。 */
    cias_send_options_t options = {
        .ota_allowed = (cmd & 0xFF00) == 0x0500,
    };
    (void)cias_send(cmd, DEF_FILL, len, data, &options);
}

/* ── US673 本地刷写桥接（透传）────────────────────────────────────────────── */

/* 保存 US673 到 PC 的桥接数据接收回调。 */
void drv_us673_set_bridge_host_sink(drv_us673_host_sink_cb_t cb)
{
    /* 保存桥接数据的主机接收回调。 */
    s_bridge_host_sink = cb;
}

/* 查询 UART2 当前是否由本地刷写桥接独占。 */
bool drv_us673_bridge_active(void)
{
    /* 返回当前桥接透传状态。 */
    return s_bridge_active;
}

/* 桥接数据流必须保持为纯 CIAS 字节，丢弃全部 ESP_LOG 输出。 */
static int bridge_silent_vprintf(const char *fmt, va_list ap)
{
    /* 丢弃桥接期间的全部 ESP 日志输出。 */
    (void)fmt;
    (void)ap;
    return 0;
}

/* 在互斥门禁内进入原始桥接，关闭日志并清除旧 CIAS 待发帧。 */
void drv_us673_bridge_enter(void)
{
    /* 串行检查桥接、OTA 和工厂模式，避免切换冲突。 */
    if (!s_cias_res.tx_mutex) {
        return;
    }
    xSemaphoreTake(s_cias_res.tx_mutex, portMAX_DELAY);
    /* 桥接已占用、OTA 正在运行、其它切换未结束或录音测试已预约时，拒绝桥接。 */
    if (s_bridge_active ||
        drv_us673_is_ota_running() ||
        us673_transitioning() ||
        drv_us673_record_reserved())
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
    if (s_cias_res.tx_queue) {
        xQueueReset(s_cias_res.tx_queue);
    }
    xSemaphoreGive(s_cias_res.tx_mutex);
}

/* 将 PC 原始字节写入 UART2，并跨分片识别桥接退出魔数。 */
void drv_us673_bridge_forward(const uint8_t *data, int len)
{
    /* 仅在桥接有效且存在数据时执行透传。 */
    if (!s_bridge_active || len <= 0) {
        return;
    }
    /* 跨分片匹配退出魔数，完整命中后重启。 */
    for (int i = 0; i < len; i++) {
        if (data[i] == BRIDGE_EXIT_MAGIC[s_bridge_exit_match]) {
            if (++s_bridge_exit_match >= sizeof(BRIDGE_EXIT_MAGIC)) {
                esp_restart();
            }
        } else {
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
    return cmd == BYLE_CODEC_CIAS_GET_VERSION || cmd == BYLE_CODEC_SET_DEC_TYPE ||
           cmd == BYLE_CODEC_SET_ENC_TYPE || cmd == BYLE_CODEC_EXIT_WAKE_UP ||
           cmd == BYLE_CODEC_SET_WAKE_ENABLE;
}

/* CIAS 发送任务：串行复核独占门禁与播放代次后写入 UART2。 */
void cias_tx_task(void *arg)
{
    /* 持续从队列取帧，停止运行时退出任务。 */
    (void)arg;
    cias_tx_frame_t pkt;
    while (1) {
        if (xQueueReceive(s_cias_res.tx_queue, &pkt, pdMS_TO_TICKS(50)) != pdTRUE) {
            if (!us673_running()) {
                break;
            }
            continue;
        }
        /* 串行校验桥接、OTA 和所有者状态，丢弃已失效帧。 */
        xSemaphoreTake(s_cias_res.tx_mutex, portMAX_DELAY);
        if (!us673_running()) {
            xSemaphoreGive(s_cias_res.tx_mutex);
            break;
        }
        cias_head_t *h = (cias_head_t *)pkt.frame;
        /* owner_gen 为 volatile 单字,直接比对(引擎串行写,出队只读)。 */
        /* 桥接占用、OTA 禁止、静默期非恢复命令或播放代次失效时，丢弃当前帧。 */
        if (s_bridge_active ||
            (drv_us673_is_ota_running() && !pkt.ota_allowed) ||
            (s_link_quiesced && !cias_recovery_command(h->type)) ||
            (pkt.owner_guarded && pkt.owner_gen != play_owner_generation()))
        {
            xSemaphoreGive(s_cias_res.tx_mutex);
            continue;
        }
        /* 通过 UART 发出有效帧，数据类高频帧不打印日志。 */
        uart_write_bytes(CIAS_UART_NUM, pkt.frame, pkt.total_len);
        xSemaphoreGive(s_cias_res.tx_mutex);
        if (h->type != BYLE_CODEC_PLAY_DATA_RECV && h->type != BYLE_CODEC_OTA_DATA) {
            cias_log_frame("TX", h->type, pkt.frame + sizeof(cias_head_t), h->len);
        }
    }
    vTaskSuspend(NULL);
}

/**
 * @brief 等待 US673 就绪并排入默认配置
 *
 * @param strict true 表示握手或排队失败即返回失败，false 表示保持冷启动容错
 * @return true 表示配置帧均已排队，false 表示握手或排队失败
 */
static bool cias_config_after_ready_impl(bool strict)
{
    bool ready = false; /* 芯片就绪标记 */
    int i = 0;          /* 握手轮询次数 */
    for (i = 0; i < 20; i++)
    {
        xSemaphoreTake(s_cias_res.audio_ready_sem, 0);
        s_cias.version_query_pending = true; /* 标记本轮主动握手 */
        (void)cias_send(BYLE_CODEC_CIAS_GET_VERSION, DEF_FILL, 0, NULL, NULL);
        /* 二百五十毫秒内收到就绪信号时，结束轮询。 */
        if (xSemaphoreTake(s_cias_res.audio_ready_sem, pdMS_TO_TICKS(250)) == pdTRUE)
        {
            ready = true;
            break;
        }
    }
    /* 芯片按时就绪时，记录握手成功。 */
    if (ready)
    {
        joyinside_log_info(TAG, "US673 ready");
    }
    else
    {
        joyinside_log_warn(TAG, "US673 did not answer version query in 5s, pushing config anyway");
        /* 严格恢复模式下，握手超时直接失败。 */
        if (strict)
        {
            return false;
        }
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

/* ── 命令处理 ────────────────────────────────────────────────────────────── */

/* 分发一帧已完成长度与校验和验证的 CIAS 命令。 */
static void cias_command_handler(uint16_t cmd, uint32_t fill, const uint8_t *data, uint16_t len)
{
    /* 过滤高频数据帧后记录命令，并按类型分发处理；PCM中间帧、播放拉取、OTA数据确认和录音PCM帧每秒数十条，禁止逐帧打印。 */
    if (cmd != BYLE_CODEC_PCM_MIDDLE &&
        cmd != BYLE_CODEC_PLAY_DATA_GET &&
        cmd != BYLE_CODEC_OTA_DATA_OK &&
        cmd != BYLE_CODEC_RECORD_PCM_DATA) {
        cias_log_frame("RX", cmd, data, len);
    }

    /* 阶段一：麦克风、唤醒和离线识别帧转交 mic 模块。 */
    switch (cmd) {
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
        case BYLE_CODEC_CIAS_AUDIO_SYS_READY:
            /* 唤醒启动握手等待方。 */
            if (s_cias_res.audio_ready_sem) {
                xSemaphoreGive(s_cias_res.audio_ready_sem);
            }
            break;
        case BYLE_CODEC_CIAS_GET_VERSION:
            /* 记录版本并唤醒启动握手等待方。 */
            if (len > 0) {
                char ver[64] = {0};
                int copy = len < (int)sizeof(ver) - 1 ? len : (int)sizeof(ver) - 1;
                memcpy(ver, data, copy);
                joyinside_log_info(TAG, "US673 version: %s", ver);
            }
            if (s_cias_res.audio_ready_sem) {
                xSemaphoreGive(s_cias_res.audio_ready_sem);
            }
            break;
        case 0x050C: { /* US673 AT 版本上报“2.0.9”，仅由 byle_codec_init 发送 */
            bool restarted = false;
            if (s_cias.version_query_pending) {
                s_cias.version_query_pending = false;   /* 启动握手的预期应答 */
            } else {
                us673_mark_restarted();
                restarted = true;
            }
            if (restarted) {
                joyinside_log_warn(TAG, "US673 re-initialized mid-session (unsolicited 0x050C): play engine state lost");
                if (s_cb.on_restarted) {
                    s_cb.on_restarted(s_cb.ctx);
                }
            }
            break;
        }
        /* 阶段四：未被业务模块消费的 0x05xx 命令统一交给 OTA 回调。 */
        default:
            if ((cmd & 0xFF00) == 0x0500) {
                us673_ota_dispatch_frame(cmd, data, len);
            }
            break;
    }
}

/* 功能：结算一次魔数重同步，累计失步期间丢弃的字节并按间隔限流打印统计。
 * 参数：无。
 * 返回：无。 */
static void cias_resync_report(void)
{
    /* 本次失步期间丢弃的字节数。 */
    uint32_t skipped = s_cias.skip_run_bytes;
    s_cias.skip_run_bytes = 0;
    s_cias.resync_bytes += skipped;
    s_cias.resync_runs++;
    /* 距上次告警不足限流间隔时只累计不打印，避免链路持续失步时刷屏。 */
    uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    if (now_ms - s_cias.resync_log_ms < CIAS_RESYNC_LOG_INTERVAL_MS)
    {
        return;
    }
    s_cias.resync_log_ms = now_ms;
    joyinside_log_warn(TAG, "RX resync: skipped=%u bytes, total_skipped=%u bytes, runs=%u, frame_drops=%u",
                       (unsigned)skipped, (unsigned)s_cias.resync_bytes,
                       (unsigned)s_cias.resync_runs, (unsigned)s_cias.frame_drops);
}

/* 增量消费任意分片的 UART 字节流，并在完整帧通过校验后分发。 */
static void cias_frame_feed(const uint8_t *buf, int len)
{
    /* 按解析状态逐段消费 UART 输入。 */
    int i = 0;
    while (i < len) {
        switch (s_cias.parse.state) {
            case PARSE_STATE_MAGIC:
                /* 搜索完整魔数，并保留可能的跨分片前缀。 */
                s_cias.parse.buf[s_cias.parse.index++] = buf[i++];
                if (s_cias.parse.index == 4) {
                    static const uint8_t magic_le[4] = {0xA5, 0xA5, 0x5A, 0x5A};
                    if (memcmp(s_cias.parse.buf, magic_le, 4) == 0) {
                        /* 重新对齐成功时结算本次失步期间丢弃的字节。 */
                        if (s_cias.skip_run_bytes > 0)
                        {
                            cias_resync_report();
                        }
                        s_cias.parse.state = PARSE_STATE_HEADER;
                    } else {
                        bool found = false;
                        /* 本窗口确认丢弃的字节数；未保留前缀时整个4字节窗口全部丢弃。 */
                        uint32_t dropped = 4;
                        for (int k = 1; k < 4; k++) {
                            if (s_cias.parse.buf[k] == 0xA5 || s_cias.parse.buf[k] == 0x5A) {
                                int new_len = 4 - k;
                                memmove(s_cias.parse.buf, &s_cias.parse.buf[k], new_len);
                                s_cias.parse.index = new_len;
                                /* 仅保留末尾 k 字节作为可能的新魔数前缀，其前 k 字节确认丢弃。 */
                                dropped = (uint32_t)k;
                                found = true;
                                break;
                            }
                        }
                        if (!found) {
                            s_cias.parse.index = 0;
                        }
                        s_cias.skip_run_bytes += dropped;
                    }
                }
                break;
            case PARSE_STATE_HEADER:
                /* 收齐帧头后校验长度，并选择直接分发或继续收负载。 */
                s_cias.parse.buf[s_cias.parse.index++] = buf[i++];
                if (s_cias.parse.index == sizeof(cias_head_t)) {
                    memcpy(&s_cias.parse.header, s_cias.parse.buf, sizeof(cias_head_t));
                    if (s_cias.parse.header.len > CIAS_MAX_DATA_LEN) {
                        joyinside_log_warn(TAG, "RX drop bad len=%u cmd=0x%04X, resync",
                                 s_cias.parse.header.len, s_cias.parse.header.type);
                        s_cias.frame_drops++;
                        s_cias.parse.state = PARSE_STATE_MAGIC;
                        s_cias.parse.index = 0;
                    } else if (s_cias.parse.header.len > 0) {
                        s_cias.parse.state = PARSE_STATE_DATA;
                    } else {
                        cias_command_handler(s_cias.parse.header.type, s_cias.parse.header.fill_data, NULL, 0);
                        s_cias.parse.state = PARSE_STATE_MAGIC;
                        s_cias.parse.index = 0;
                    }
                }
                break;
            case PARSE_STATE_DATA: {
                /* 分片收齐负载，校验通过后分发并复位解析器。 */
                int frame_total = sizeof(cias_head_t) + s_cias.parse.header.len;
                int need = frame_total - s_cias.parse.index;
                int avail = len - i;
                int take = need < avail ? need : avail;
                memcpy(s_cias.parse.buf + s_cias.parse.index, &buf[i], take);
                s_cias.parse.index += take;
                i += take;
                if (s_cias.parse.index >= frame_total) {
                    uint8_t *data_ptr = s_cias.parse.buf + sizeof(cias_head_t);
                    uint16_t calc = cias_checksum(data_ptr, s_cias.parse.header.len);
                    if (calc == s_cias.parse.header.checksum) {
                        cias_command_handler(s_cias.parse.header.type, s_cias.parse.header.fill_data,
                                             data_ptr, s_cias.parse.header.len);
                    } else {
                        joyinside_log_warn(TAG, "RX drop checksum cmd=0x%04X len=%u calc=0x%04X hdr=0x%04X",
                                 s_cias.parse.header.type, s_cias.parse.header.len, calc, s_cias.parse.header.checksum);
                        s_cias.frame_drops++;
                    }
                    s_cias.parse.state = PARSE_STATE_MAGIC;
                    s_cias.parse.index = 0;
                }
                break;
            }
        }
    }
}

/* CIAS 接收任务：在桥接透传与协议分帧两条数据路径间切换。 */
void cias_rx_task(void *arg)
{
    /* 分配 UART 接收缓冲，失败则结束任务。 */
    (void)arg;
    uint8_t *rx_buf = app_mem_alloc(CIAS_UART_BUF_SIZE);
    if (!rx_buf) {
        joyinside_log_err(TAG, "RX task: OOM for rx buffer");
        vTaskSuspend(NULL);
        return;
    }
    /* 持续读取 UART；桥接模式透传，否则交给 CIAS 解析器。 */
    while (us673_running()) {
        /* 每轮先排空事件队列：桥接分支会 continue，放在循环顶部才能保证两条路径都被观测。 */
        cias_rx_events_drain();
        int len = uart_read_bytes(CIAS_UART_NUM, rx_buf, CIAS_UART_BUF_SIZE, pdMS_TO_TICKS(10));
        /* 收到复位请求时，丢弃本次读取并清空旧解析状态。 */
        if (s_parser_reset_pending)
        {
            memset(&s_cias.parse, 0, sizeof(s_cias.parse));
            s_cias.version_query_pending = false;
            s_parser_reset_pending = false;
            len = 0;
        }
        if (s_bridge_active) {
            /* 桥接时原样转发 UART2 数据，约 30 秒无字节活动则重启。 */
            if (len > 0) {
                if (s_bridge_host_sink) {
                    s_bridge_host_sink(rx_buf, len);
                }
                s_bridge_last_us = esp_timer_get_time();
            } else if (esp_timer_get_time() - s_bridge_last_us > BRIDGE_IDLE_TIMEOUT_US) {
                esp_restart();
            }
            continue;
        }
        if (len > 0) {
            cias_frame_feed(rx_buf, len);
        }
    }
    app_mem_free(rx_buf);
    vTaskSuspend(NULL);
}

/* ── 电源控制 ────────────────────────────────────────────────────────────── */

/* 配置 US673 电源控制 GPIO 为普通推挽输出。 */
static void us673_power_gpio_init(void)
{
    /* 将 US673 电源引脚配置为无上下拉的普通输出。 */
    gpio_config_t io_conf = {
        .pin_bit_mask = 1ULL << US673_POWER_PIN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
}

/* 解除 GPIO 保持并拉低电源脚，使 US673 上电。 */
void drv_us673_power_on(void)
{
    /* 解除保持并拉低电源控制脚，开启 US673。 */
    gpio_hold_dis(US673_POWER_PIN);
    us673_power_gpio_init();
    gpio_set_level(US673_POWER_PIN, 0);   /* 低电平开启 */
}

/* 拉高并锁存电源脚，使 US673 在当前运行期及深睡期间保持断电。 */
void drv_us673_power_off(void)
{
    /* 拉高电源控制脚，并在深睡期间保持关机电平。 */
    us673_power_gpio_init();
    gpio_set_level(US673_POWER_PIN, 1);   /* 高电平关闭 */
    gpio_hold_en(US673_POWER_PIN);
    gpio_deep_sleep_hold_en();
}
