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

/* CIAS协议层独占帧解析、启动握手和链路静默。 */
static struct {
    struct {
        uint8_t buf[CIAS_FRAME_BUF_LEN]; /* 当前正在组装的接收帧 */
        uint16_t index;                  /* 接收帧已写入字节数 */
        uint8_t state;                   /* 当前帧解析阶段 */
        cias_head_t header;              /* 已解析的当前帧头 */
    } parse;
    volatile bool version_query_pending; /* 启动版本查询尚未收到初始化上报 */
} s_cias;

/* 清空 CIAS 解析器和启动握手状态。 */
void cias_runtime_reset(void)
{
    memset(&s_cias, 0, sizeof(s_cias));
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

/* 统一 CIAS 发送。owner_guarded 按命令自动判定(播放命令带所有者代次,
   TX 出队时与当前 owner_gen 比对,新接管自动丢弃旧帧);owner_gen 传
   UINT32_MAX 表示取当前代次;wait_ticks=0 为非阻塞。 */
bool cias_tx(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf,
             bool ota_allowed, uint32_t owner_gen, TickType_t wait_ticks)
{
    /* 先检查运行状态、OTA 限制和帧参数，拒绝无效发送。 */
    if (!us673_running() || s_bridge_active || !s_cias_res.tx_queue) {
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
        pkt.owner_gen = (owner_gen == UINT32_MAX) ? play_owner_generation() : owner_gen;
    }

    /* 默认非阻塞:可重发的播放/OTA 数据由对端重新请求;一次性控制帧传
       wait_ticks 等待队列容量。 */
    if (xQueueSend(s_cias_res.tx_queue, &pkt, wait_ticks) != pdTRUE) {
        joyinside_log_warn(TAG, "TX queue full, dropped frame cmd=0x%04X", cmd);
        return false;
    }
    return true;
}

/* 将普通帧按当前播放所有者代次非阻塞排入 CIAS TX 队列。 */
void cias_send(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf)
{
    /* 以当前所有者代次非阻塞发送普通 CIAS 帧。 */
    (void)cias_tx(cmd, fill, len, buf, false, UINT32_MAX, 0);
}

/* 兼容薄包装:数据帧(非阻塞/当前所有者)、一次性控制帧(等待容量)、
   指定所有者的控制帧。核心逻辑均在 cias_tx。 */
/* 按调用方指定的 OTA 放行属性非阻塞发送 CIAS 帧。 */
bool cias_send_ex(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf, bool ota_allowed)
{
    /* 按调用方指定的 OTA 放行策略发送普通帧。 */
    return cias_tx(cmd, fill, len, buf, ota_allowed, UINT32_MAX, 0);
}

/* 在限定时间内等待一次性控制帧进入 CIAS TX 队列。 */
bool cias_send_control_wait(uint16_t cmd, TickType_t wait_ticks)
{
    /* 在限定时间内等待控制帧进入发送队列。 */
    return cias_tx(cmd, DEF_FILL, 0, NULL, false, UINT32_MAX, wait_ticks);
}

/* 将控制帧绑定到指定播放器所有者代次后非阻塞发送。 */
bool cias_send_owner_control(uint16_t cmd, uint32_t owner_gen)
{
    /* 使用指定所有者代次非阻塞发送控制帧。 */
    return cias_tx(cmd, DEF_FILL, 0, NULL, false, owner_gen, 0);
}

/* 将上层原始命令映射为普通或 OTA CIAS 帧并排队发送。 */
void drv_us673_cias_send_raw(uint16_t cmd, const uint8_t *data, uint16_t len)
{
    /* 按命令字识别 OTA 帧并转入统一发送路径。 */
    bool ota_frame = (cmd & 0xFF00) == 0x0500;
    cias_send_ex(cmd, DEF_FILL, len, data, ota_frame);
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
    if (s_bridge_active || drv_us673_is_ota_running() || us673_transitioning()) {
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
        if (s_bridge_active || (drv_us673_is_ota_running() && !pkt.ota_allowed) ||
            (pkt.owner_guarded && pkt.owner_gen != play_owner_generation())) {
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

/* 每 250 ms 查询一次 GET_VERSION，最多等待 5 秒，就绪后下发编解码配置。 */
void cias_config_after_ready(void)
{
    /* 周期查询版本，最多等待 5 秒确认 US673 就绪。 */
    bool ready = false;
    for (int i = 0; i < 20; i++) {
        xSemaphoreTake(s_cias_res.audio_ready_sem, 0);
        s_cias.version_query_pending = true;   /* 下一条 0x050C 属于本次握手 */
        cias_send(BYLE_CODEC_CIAS_GET_VERSION, DEF_FILL, 0, NULL);
        if (xSemaphoreTake(s_cias_res.audio_ready_sem, pdMS_TO_TICKS(250)) == pdTRUE) {
            ready = true;
            break;
        }
    }
    /* version_query_pending 留待 0x050C 清零，避免其他就绪应答先到时将迟到的 0x050C 误判为运行中重启。 */
    if (ready) {
        joyinside_log_info(TAG, "US673 ready");
    } else {
        joyinside_log_warn(TAG, "US673 did not answer version query in 5s, pushing config anyway");
    }
    /* 无论握手结果如何，下发编解码配置并恢复唤醒设置。 */
    uint32_t dec = CIAS_DEC_TYPE_MP3;
    cias_send(BYLE_CODEC_SET_DEC_TYPE, DEF_FILL, 4, (uint8_t *)&dec);
    uint32_t enc = CIAS_ENC_TYPE_OPUS;
    cias_send(BYLE_CODEC_SET_ENC_TYPE, DEF_FILL, 4, (uint8_t *)&enc);
    cias_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL);
    drv_us673_set_wake_enable(drv_us673_get_wake_enable());
}

/* 可靠排队 EXIT_WAKE_UP；OTA 接管时可显式允许该帧穿越门控。 */
bool cias_queue_mic_stop(bool ota_allowed)
{
    /* EXIT_WAKE_UP 是不可重发的一次性控制帧，需等待队列容量而非直接丢弃。 */
    if (!us673_running() || s_bridge_active || !s_cias_res.tx_queue) {
        return false;
    }
    if (drv_us673_is_ota_running() && !ota_allowed) {
        return true;   /* OTA 接管流程已排入最终的麦克风停止帧 */
    }

    /* 构造允许按需穿越 OTA 状态的停止采集帧。 */
    cias_tx_frame_t pkt = {0};
    cias_head_t *head = (cias_head_t *)pkt.frame;
    head->magic = CIAS_STANDARD_MAGIC;
    head->type = BYLE_CODEC_EXIT_WAKE_UP;
    head->version = 0x01;
    head->fill_data = DEF_FILL;
    pkt.total_len = sizeof(cias_head_t);
    pkt.ota_allowed = ota_allowed;

    if (xQueueSend(s_cias_res.tx_queue, &pkt, pdMS_TO_TICKS(50)) != pdTRUE) {
        joyinside_log_warn(TAG, "TX queue full, MIC stop not queued");
        return false;
    }
    return true;
}

/* ── 命令处理 ────────────────────────────────────────────────────────────── */

/* 分发一帧已完成长度与校验和验证的 CIAS 命令。 */
static void cias_command_handler(uint16_t cmd, uint32_t fill, const uint8_t *data, uint16_t len)
{
    /* 过滤高频数据帧后记录命令，并按类型分发处理。 */
    if (cmd != BYLE_CODEC_PCM_MIDDLE &&
        cmd != BYLE_CODEC_PLAY_DATA_GET &&
        cmd != BYLE_CODEC_OTA_DATA_OK) {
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
                        s_cias.parse.state = PARSE_STATE_HEADER;
                    } else {
                        bool found = false;
                        for (int k = 1; k < 4; k++) {
                            if (s_cias.parse.buf[k] == 0xA5 || s_cias.parse.buf[k] == 0x5A) {
                                int new_len = 4 - k;
                                memmove(s_cias.parse.buf, &s_cias.parse.buf[k], new_len);
                                s_cias.parse.index = new_len;
                                found = true;
                                break;
                            }
                        }
                        if (!found) {
                            s_cias.parse.index = 0;
                        }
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
        int len = uart_read_bytes(CIAS_UART_NUM, rx_buf, CIAS_UART_BUF_SIZE, pdMS_TO_TICKS(10));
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
