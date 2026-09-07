/*
 * drv_us673 CIAS 协议层:帧序列化/收发任务/命令分发/本地桥接/电源控制。
 * 播放状态与引擎在 drv_us673.c;本文件只读写 UART、向引擎发消息。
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

const char *TAG = "drv_us673";

static uint16_t cias_checksum(const uint8_t *data, uint16_t data_len)
{
    /* 累加负载字节并截取低 16 位作为校验值。 */
    uint32_t sum = 0;
    for (int i = 0; i < data_len; i++) {
        sum += data[i];
    }
    return (uint16_t)(sum & 0xFFFF);
}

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
    if (!s_g.running || s_bridge_active || !s_g.tx_queue) {
        return false;
    }
    if (s_g.ota_running && !ota_allowed) {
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
        pkt.owner_gen = (owner_gen == UINT32_MAX) ? s_g.owner_gen : owner_gen;
    }

    /* 默认非阻塞:可重发的播放/OTA 数据由对端重新请求;一次性控制帧传
       wait_ticks 等待队列容量。 */
    if (xQueueSend(s_g.tx_queue, &pkt, wait_ticks) != pdTRUE) {
        joyinside_log_warn(TAG, "TX queue full, dropped frame cmd=0x%04X", cmd);
        return false;
    }
    return true;
}

void cias_send(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf)
{
    /* 以当前所有者代次非阻塞发送普通 CIAS 帧。 */
    (void)cias_tx(cmd, fill, len, buf, false, UINT32_MAX, 0);
}

/* 兼容薄包装:数据帧(非阻塞/当前所有者)、一次性控制帧(等待容量)、
   指定所有者的控制帧。核心逻辑均在 cias_tx。 */
bool cias_send_ex(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf, bool ota_allowed)
{
    /* 按调用方指定的 OTA 放行策略发送普通帧。 */
    return cias_tx(cmd, fill, len, buf, ota_allowed, UINT32_MAX, 0);
}

bool cias_send_control_wait(uint16_t cmd, TickType_t wait_ticks)
{
    /* 在限定时间内等待控制帧进入发送队列。 */
    return cias_tx(cmd, DEF_FILL, 0, NULL, false, UINT32_MAX, wait_ticks);
}

bool cias_send_owner_control(uint16_t cmd, uint32_t owner_gen)
{
    /* 使用指定所有者代次非阻塞发送控制帧。 */
    return cias_tx(cmd, DEF_FILL, 0, NULL, false, owner_gen, 0);
}

void drv_us673_cias_send_raw(uint16_t cmd, const uint8_t *data, uint16_t len)
{
    /* 按命令字识别 OTA 帧并转入统一发送路径。 */
    bool ota_frame = (cmd & 0xFF00) == 0x0500;
    cias_send_ex(cmd, DEF_FILL, len, data, ota_frame);
}

void drv_us673_set_ota_frame_handler(drv_us673_ota_frame_cb_t cb, void *ctx)
{
    /* 保存 OTA 帧回调及其上下文。 */
    s_ota_frame_cb = cb;
    s_ota_frame_ctx = ctx;
}

/* ── US673 本地刷写桥接（透传）────────────────────────────────────────────── */

void drv_us673_set_bridge_host_sink(drv_us673_host_sink_cb_t cb)
{
    /* 保存桥接数据的主机接收回调。 */
    s_bridge_host_sink = cb;
}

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

void drv_us673_bridge_enter(void)
{
    /* 串行检查桥接、OTA 和工厂模式，避免切换冲突。 */
    if (!s_g.tx_mutex) {
        return;
    }
    xSemaphoreTake(s_g.tx_mutex, portMAX_DELAY);
    if (s_bridge_active || s_g.ota_running || s_g.factory_transition) {
        xSemaphoreGive(s_g.tx_mutex);
        return;
    }
    /* 关闭日志并初始化桥接状态，保持 UART 字节流纯净。 */
    esp_log_level_set("*", ESP_LOG_NONE);
    esp_log_set_vprintf(bridge_silent_vprintf);
    s_bridge_last_us = esp_timer_get_time();
    s_bridge_exit_match = 0;
    s_bridge_active = true;
    /* TX 任务被互斥锁隔离时清空待发 CIAS 帧。 */
    if (s_g.tx_queue) {
        xQueueReset(s_g.tx_queue);
    }
    xSemaphoreGive(s_g.tx_mutex);
}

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

void cias_tx_task(void *arg)
{
    /* 持续从队列取帧，停止运行时退出任务。 */
    (void)arg;
    cias_tx_frame_t pkt;
    while (1) {
        if (xQueueReceive(s_g.tx_queue, &pkt, pdMS_TO_TICKS(50)) != pdTRUE) {
            if (!s_g.running) {
                break;
            }
            continue;
        }
        /* 串行校验桥接、OTA 和所有者状态，丢弃已失效帧。 */
        xSemaphoreTake(s_g.tx_mutex, portMAX_DELAY);
        if (!s_g.running) {
            xSemaphoreGive(s_g.tx_mutex);
            break;
        }
        cias_head_t *h = (cias_head_t *)pkt.frame;
        /* owner_gen 为 volatile 单字,直接比对(引擎串行写,出队只读)。 */
        if (s_bridge_active || (s_g.ota_running && !pkt.ota_allowed) ||
            (pkt.owner_guarded && pkt.owner_gen != s_g.owner_gen)) {
            xSemaphoreGive(s_g.tx_mutex);
            continue;
        }
        /* 通过 UART 发出有效帧，数据类高频帧不打印日志。 */
        uart_write_bytes(CIAS_UART_NUM, pkt.frame, pkt.total_len);
        xSemaphoreGive(s_g.tx_mutex);
        if (h->type != BYLE_CODEC_PLAY_DATA_RECV && h->type != BYLE_CODEC_OTA_DATA) {
            cias_log_frame("TX", h->type, pkt.frame + sizeof(cias_head_t), h->len);
        }
    }
    vTaskDelete(NULL);
}

/* 每 250 ms 查询一次 GET_VERSION，最多等待 5 秒，就绪后下发编解码配置。 */
void cias_config_after_ready(void)
{
    /* 周期查询版本，最多等待 5 秒确认 US673 就绪。 */
    bool ready = false;
    for (int i = 0; i < 20; i++) {
        xSemaphoreTake(s_g.audio_ready_sem, 0);
        s_g.version_query_pending = true;   /* 下一条 0x050C 属于本次握手 */
        cias_send(BYLE_CODEC_CIAS_GET_VERSION, DEF_FILL, 0, NULL);
        if (xSemaphoreTake(s_g.audio_ready_sem, pdMS_TO_TICKS(250)) == pdTRUE) {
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
    drv_us673_set_wake_enable(s_g.wake_enable);
}

bool cias_queue_mic_stop(bool ota_allowed)
{
    /* EXIT_WAKE_UP 是不可重发的一次性控制帧，需等待队列容量而非直接丢弃。 */
    if (!s_g.running || s_bridge_active || !s_g.tx_queue) {
        return false;
    }
    if (s_g.ota_running && !ota_allowed) {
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

    if (xQueueSend(s_g.tx_queue, &pkt, pdMS_TO_TICKS(50)) != pdTRUE) {
        joyinside_log_warn(TAG, "TX queue full, MIC stop not queued");
        return false;
    }
    return true;
}

/* ── 命令处理 ────────────────────────────────────────────────────────────── */

static void cias_command_handler(uint16_t cmd, const uint8_t *data, uint16_t len)
{
    /* 过滤高频数据帧后记录命令，并按类型分发处理。 */
    if (cmd != BYLE_CODEC_PCM_MIDDLE && cmd != BYLE_CODEC_PLAY_DATA_GET &&
        cmd != BYLE_CODEC_OTA_DATA_OK) {
        cias_log_frame("RX", cmd, data, len);
    }

    switch (cmd) {
        case BYLE_CODEC_WAKE_UP:
            /* 工厂音频模式下，提示音停止录音，回环模式保持录音。 */
            if (s_g.factory_tone) {
                if (s_g.factory_tone != FACTORY_LOOPBACK) {
                    cias_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL);
                }
                break;
            }
            /* OTA 期间忽略唤醒，避免事件和提示音帧干扰 UART2 传输。 */
            if (s_g.ota_running) {
                joyinside_log_warn(TAG, "OTA in progress, ignoring wake");
                break;
            }
            if (!s_g.wake_enable) {
                cias_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL);
                break;
            }
            /* 新固件用 4 字节 float32 携带唤醒词能量，旧固件无负载。 */
            s_g.wake_rms_valid = (len == sizeof(float));
            if (s_g.wake_rms_valid) {
                memcpy(&s_g.wake_rms, data, sizeof(float));
            }
            s_g.wake_pending = true;
            if (s_cb.on_wake) {
                s_cb.on_wake(s_cb.ctx);
            }
            break;
        case BYLE_CODEC_VAD_START:
            /* 新一轮语音活动开始时清空旧编码数据。 */
            drv_us673_encode_reset();
            break;
        case BYLE_CODEC_PCM_MIDDLE: {
            if (s_g.ota_running) {
                break;
            }
            /* 回环模式将麦克风 PCM 直接写入播放环，跳过对话门控。 */
            if (s_g.factory_tone == FACTORY_LOOPBACK) {
                xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
                play_ring_write(data, len);
                play_serve_get_locked();   /* 若已有 GET 等待则立即回送 */
                xSemaphoreGive(s_g.play_mutex);
                break;
            }
            if (len > ENCODE_DATA_MAX_LEN) {
                break;
            }
            /* 对话未激活时丢弃上行，避免重启后残留的麦克风数据。 */
            if (!cb_chat_active()) {
                break;
            }
            /* 半双工模式从 ASR 结束到回复完成期间禁止上行。 */
            if (!s_g.multi_dialogue && s_g.cloud.hd_block) {
                break;
            }
            /* 单轮模式播放本地提示音时禁止麦克风上行。 */
            if (!s_g.multi_dialogue && play_is_prompt(s_g.play)) {
                break;
            }
            encode_packet_t pkt;
            pkt.len = len;
            memcpy(pkt.data, data, len);
            if (xQueueSend(s_g.encode_queue, &pkt, 0) == pdPASS && s_cb.on_uplink_ready) {
                s_cb.on_uplink_ready(s_cb.ctx);
            }
            break;
        }
        case BYLE_CODEC_PCM_FINISH:
        case BYLE_CODEC_VAD_END:
        case BYLE_CODEC_EXIT_WAKE_UP:
            /* 这些状态通知无需驱动侧动作。 */
            break;
        case BYLE_CODEC_SEND_ASR_TIMEOUT:
            /* 非 OTA 状态下转发离线 ASR 超时。 */
            if (!s_g.ota_running && s_cb.on_offline_asr_timeout) {
                s_cb.on_offline_asr_timeout(s_cb.ctx);
            }
            break;
        case BYLE_CODEC_CIAS_SEND_KEY_WORD:
            /* 非 OTA 状态下转发离线关键词。 */
            if (!s_g.ota_running && s_cb.on_offline_keyword && data && len > 0) {
                joyinside_log_info(TAG, "Offline keyword: %.*s", (int)len, (const char *)data);
                s_cb.on_offline_keyword(data, len, s_cb.ctx);
            }
            break;
        case BYLE_CODEC_PLAY_DATA_GET:
            /* 回环直接服务 GET，其他播放源交由引擎串行处理。 */
            if (!s_g.ota_running) {
                if (s_g.factory_tone == FACTORY_LOOPBACK) {
                    /* 回环与PCM共用锁，避免并发操作播放环形缓冲。 */
                    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
                    s_g.cloud.parked_get = true;
                    play_serve_get_locked();
                    xSemaphoreGive(s_g.play_mutex);
                } else {
                    engine_post(PM_GET, 0, 0, NULL, 0);
                }
            }
            break;
        case BYLE_CODEC_PLAY_TTS_END:
            /* 将播放结束确认交由引擎推进状态。 */
            if (!s_g.ota_running) {
                engine_post(PM_TTS_END, 0, 0, NULL, 0);
            }
            break;
        case BYLE_CODEC_CIAS_AUDIO_SYS_READY:
            /* 唤醒启动握手等待方。 */
            if (s_g.audio_ready_sem) {
                xSemaphoreGive(s_g.audio_ready_sem);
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
            if (s_g.audio_ready_sem) {
                xSemaphoreGive(s_g.audio_ready_sem);
            }
            break;
        case 0x050C: { /* US673 AT 版本上报“2.0.9”，仅由 byle_codec_init 发送 */
            bool restarted = false;
            if (s_g.version_query_pending) {
                s_g.version_query_pending = false;   /* 启动握手的预期应答 */
            } else {
                s_g.us673_restarted = true;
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
        default:
            /* 将其余 0x05xx 帧交给已注册的 OTA 处理器。 */
            if (s_ota_frame_cb && (cmd & 0xFF00) == 0x0500) {
                s_ota_frame_cb(cmd, data, len, s_ota_frame_ctx);
            }
            break;
    }
}

static void cias_frame_feed(const uint8_t *buf, int len)
{
    /* 按解析状态逐段消费 UART 输入。 */
    int i = 0;
    while (i < len) {
        switch (s_g.parse.state) {
            case PARSE_STATE_MAGIC:
                /* 搜索完整魔数，并保留可能的跨分片前缀。 */
                s_g.parse.buf[s_g.parse.index++] = buf[i++];
                if (s_g.parse.index == 4) {
                    static const uint8_t magic_le[4] = {0xA5, 0xA5, 0x5A, 0x5A};
                    if (memcmp(s_g.parse.buf, magic_le, 4) == 0) {
                        s_g.parse.state = PARSE_STATE_HEADER;
                    } else {
                        bool found = false;
                        for (int k = 1; k < 4; k++) {
                            if (s_g.parse.buf[k] == 0xA5 || s_g.parse.buf[k] == 0x5A) {
                                int new_len = 4 - k;
                                memmove(s_g.parse.buf, &s_g.parse.buf[k], new_len);
                                s_g.parse.index = new_len;
                                found = true;
                                break;
                            }
                        }
                        if (!found) {
                            s_g.parse.index = 0;
                        }
                    }
                }
                break;
            case PARSE_STATE_HEADER:
                /* 收齐帧头后校验长度，并选择直接分发或继续收负载。 */
                s_g.parse.buf[s_g.parse.index++] = buf[i++];
                if (s_g.parse.index == sizeof(cias_head_t)) {
                    memcpy(&s_g.parse.header, s_g.parse.buf, sizeof(cias_head_t));
                    if (s_g.parse.header.len > CIAS_MAX_DATA_LEN) {
                        joyinside_log_warn(TAG, "RX drop bad len=%u cmd=0x%04X, resync",
                                 s_g.parse.header.len, s_g.parse.header.type);
                        s_g.parse.state = PARSE_STATE_MAGIC;
                        s_g.parse.index = 0;
                    } else if (s_g.parse.header.len > 0) {
                        s_g.parse.state = PARSE_STATE_DATA;
                    } else {
                        cias_command_handler(s_g.parse.header.type, NULL, 0);
                        s_g.parse.state = PARSE_STATE_MAGIC;
                        s_g.parse.index = 0;
                    }
                }
                break;
            case PARSE_STATE_DATA: {
                /* 分片收齐负载，校验通过后分发并复位解析器。 */
                int frame_total = sizeof(cias_head_t) + s_g.parse.header.len;
                int need = frame_total - s_g.parse.index;
                int avail = len - i;
                int take = need < avail ? need : avail;
                memcpy(s_g.parse.buf + s_g.parse.index, &buf[i], take);
                s_g.parse.index += take;
                i += take;
                if (s_g.parse.index >= frame_total) {
                    uint8_t *data_ptr = s_g.parse.buf + sizeof(cias_head_t);
                    uint16_t calc = cias_checksum(data_ptr, s_g.parse.header.len);
                    if (calc == s_g.parse.header.checksum) {
                        cias_command_handler(s_g.parse.header.type, data_ptr, s_g.parse.header.len);
                    } else {
                        joyinside_log_warn(TAG, "RX drop checksum cmd=0x%04X len=%u calc=0x%04X hdr=0x%04X",
                                 s_g.parse.header.type, s_g.parse.header.len, calc, s_g.parse.header.checksum);
                    }
                    s_g.parse.state = PARSE_STATE_MAGIC;
                    s_g.parse.index = 0;
                }
                break;
            }
        }
    }
}

void cias_rx_task(void *arg)
{
    /* 分配 UART 接收缓冲，失败则结束任务。 */
    (void)arg;
    uint8_t *rx_buf = app_mem_alloc(CIAS_UART_BUF_SIZE);
    if (!rx_buf) {
        joyinside_log_err(TAG, "RX task: OOM for rx buffer");
        vTaskDelete(NULL);
        return;
    }
    /* 持续读取 UART；桥接模式透传，否则交给 CIAS 解析器。 */
    while (s_g.running) {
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
    vTaskDelete(NULL);
}

/* ── 电源控制 ────────────────────────────────────────────────────────────── */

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

void drv_us673_power_on(void)
{
    /* 解除保持并拉低电源控制脚，开启 US673。 */
    gpio_hold_dis(US673_POWER_PIN);
    us673_power_gpio_init();
    gpio_set_level(US673_POWER_PIN, 0);   /* 低电平开启 */
}

void drv_us673_power_off(void)
{
    /* 拉高电源控制脚，并在深睡期间保持关机电平。 */
    us673_power_gpio_init();
    gpio_set_level(US673_POWER_PIN, 1);   /* 高电平关闭 */
    gpio_hold_en(US673_POWER_PIN);
    gpio_deep_sleep_hold_en();
}
