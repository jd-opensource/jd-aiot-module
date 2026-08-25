/*
 * drv_us673 CIAS 协议层:帧序列化/收发任务/命令分发/本地桥接/电源控制。
 * 播放状态与引擎在 drv_us673.c;本文件只读写 UART、向引擎发消息。
 */

#include "drv_us673.h"

#include <stdio.h>
#include <stdarg.h>

#include "joyinside_log.h"
#include "esp_log.h"      /* bridge_enter silences ESP-IDF logging so no log bytes leak into the CIAS stream */
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "driver/uart.h"
#include "driver/gpio.h"

#include "app_mem.h"

const char *TAG = "drv_us673";

static uint16_t cias_checksum(const uint8_t *data, uint16_t data_len)
{
    uint32_t sum = 0;
    for (int i = 0; i < data_len; i++) {
        sum += data[i];
    }
    return (uint16_t)(sum & 0xFFFF);
}

static void cias_log_frame(const char *dir, uint16_t cmd, const uint8_t *buf, int len)
{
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

/* 统一 CIAS 发送。owner_guarded 按命令自动判定(播放命令带 owner 代次,
   TX 出队时与当前 owner_gen 比对,新接管自动丢弃旧帧);owner_gen 传
   UINT32_MAX 表示取当前代次;wait_ticks=0 为非阻塞。 */
bool cias_tx(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf,
             bool ota_allowed, uint32_t owner_gen, TickType_t wait_ticks)
{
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
    (void)cias_tx(cmd, fill, len, buf, false, UINT32_MAX, 0);
}

/* 兼容薄包装:数据帧(非阻塞/当前 owner)、一次性控制帧(等待容量)、
   owner 指定控制帧。核心逻辑均在 cias_tx。 */
bool cias_send_ex(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf, bool ota_allowed)
{
    return cias_tx(cmd, fill, len, buf, ota_allowed, UINT32_MAX, 0);
}

bool cias_send_control_wait(uint16_t cmd, TickType_t wait_ticks)
{
    return cias_tx(cmd, DEF_FILL, 0, NULL, false, UINT32_MAX, wait_ticks);
}

bool cias_send_owner_control(uint16_t cmd, uint32_t owner_gen)
{
    return cias_tx(cmd, DEF_FILL, 0, NULL, false, owner_gen, 0);
}

void drv_us673_cias_send_raw(uint16_t cmd, const uint8_t *data, uint16_t len)
{
    bool ota_frame = (cmd & 0xFF00) == 0x0500;
    cias_send_ex(cmd, DEF_FILL, len, data, ota_frame);
}

void drv_us673_set_ota_frame_handler(drv_us673_ota_frame_cb_t cb, void *ctx)
{
    s_ota_frame_cb = cb;
    s_ota_frame_ctx = ctx;
}

/* ── US673 local-flash bridge (passthrough) ──────────────────────────────── */

void drv_us673_set_bridge_host_sink(drv_us673_host_sink_cb_t cb)
{
    s_bridge_host_sink = cb;
}

bool drv_us673_bridge_active(void)
{
    return s_bridge_active;
}

/* Bridged stream must stay pure CIAS bytes; swallow all ESP_LOG output. */
static int bridge_silent_vprintf(const char *fmt, va_list ap)
{
    (void)fmt;
    (void)ap;
    return 0;
}

void drv_us673_bridge_enter(void)
{
    if (!s_g.tx_mutex) {
        return;
    }
    xSemaphoreTake(s_g.tx_mutex, portMAX_DELAY);
    if (s_bridge_active || s_g.ota_running || s_g.factory_transition) {
        xSemaphoreGive(s_g.tx_mutex);
        return;
    }
    esp_log_level_set("*", ESP_LOG_NONE);
    esp_log_set_vprintf(bridge_silent_vprintf);
    s_bridge_last_us = esp_timer_get_time();
    s_bridge_exit_match = 0;
    s_bridge_active = true;
    /* Flush queued CIAS frames while the TX task is excluded. */
    if (s_g.tx_queue) {
        xQueueReset(s_g.tx_queue);
    }
    xSemaphoreGive(s_g.tx_mutex);
}

void drv_us673_bridge_forward(const uint8_t *data, int len)
{
    if (!s_bridge_active || len <= 0) {
        return;
    }
    /* Match exit magic across reads (split-safe); full match -> restart. */
    for (int i = 0; i < len; i++) {
        if (data[i] == BRIDGE_EXIT_MAGIC[s_bridge_exit_match]) {
            if (++s_bridge_exit_match >= sizeof(BRIDGE_EXIT_MAGIC)) {
                esp_restart();
            }
        } else {
            s_bridge_exit_match = (data[i] == BRIDGE_EXIT_MAGIC[0]) ? 1 : 0;
        }
    }
    uart_write_bytes(CIAS_UART_NUM, data, len);
    s_bridge_last_us = esp_timer_get_time();
}

void cias_tx_task(void *arg)
{
    (void)arg;
    cias_tx_frame_t pkt;
    while (1) {
        if (xQueueReceive(s_g.tx_queue, &pkt, pdMS_TO_TICKS(50)) != pdTRUE) {
            if (!s_g.running) {
                break;
            }
            continue;
        }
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
        uart_write_bytes(CIAS_UART_NUM, pkt.frame, pkt.total_len);
        xSemaphoreGive(s_g.tx_mutex);
        if (h->type != BYLE_CODEC_PLAY_DATA_RECV && h->type != BYLE_CODEC_OTA_DATA) {
            cias_log_frame("TX", h->type, pkt.frame + sizeof(cias_head_t), h->len);
        }
    }
    vTaskDelete(NULL);
}

/* Poll GET_VERSION (250 ms, 5 s cap) for ready, then push codec config. */
void cias_config_after_ready(void)
{
    bool ready = false;
    for (int i = 0; i < 20; i++) {
        xSemaphoreTake(s_g.audio_ready_sem, 0);
        s_g.version_query_pending = true;   /* the next 0x050C belongs to this handshake */
        cias_send(BYLE_CODEC_CIAS_GET_VERSION, DEF_FILL, 0, NULL);
        if (xSemaphoreTake(s_g.audio_ready_sem, pdMS_TO_TICKS(250)) == pdTRUE) {
            ready = true;
            break;
        }
    }
    /* version_query_pending 不在此清零:0x0516/0x0601 应答会喂满 ready_sem 触发
       上方 break,但 US673 完成 init 的真标志是紧随其后的 0x050C(byle_codec_init
       必发)。pending 留给 0x050C 消费清零——否则 0x0516 先关窗,迟到的 0x050C 落
       窗外被误判为 mid-session 重启(挂 stale us673_restarted,书开播误触发自愈)。 */
    if (ready) {
        joyinside_log_info(TAG, "US673 ready");
    } else {
        joyinside_log_warn(TAG, "US673 did not answer version query in 5s, pushing config anyway");
    }
    uint32_t dec = CIAS_DEC_TYPE_MP3;
    cias_send(BYLE_CODEC_SET_DEC_TYPE, DEF_FILL, 4, (uint8_t *)&dec);
    uint32_t enc = CIAS_ENC_TYPE_OPUS;
    cias_send(BYLE_CODEC_SET_ENC_TYPE, DEF_FILL, 4, (uint8_t *)&enc);
    cias_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL);
    drv_us673_set_wake_enable(s_g.wake_enable);
}

bool cias_queue_mic_stop(bool ota_allowed)
{
    /* EXIT_WAKE_UP is a one-shot control frame: unlike playback data, US673
       cannot request it again, so wait for queue capacity instead of dropping it. */
    if (!s_g.running || s_bridge_active || !s_g.tx_queue) {
        return false;
    }
    if (s_g.ota_running && !ota_allowed) {
        return true;   /* OTA takeover already queued the definitive MIC stop */
    }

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

/* ── command handling ────────────────────────────────────────────────────── */

static void cias_command_handler(uint16_t cmd, const uint8_t *data, uint16_t len)
{
    if (cmd != BYLE_CODEC_PCM_MIDDLE && cmd != BYLE_CODEC_PLAY_DATA_GET &&
        cmd != BYLE_CODEC_OTA_DATA_OK) {
        cias_log_frame("RX", cmd, data, len);
    }

    switch (cmd) {
        case BYLE_CODEC_WAKE_UP:
            /* Factory audio: tone stops recording (EXIT_WAKE_UP); loopback ignores. */
            if (s_g.factory_tone) {
                if (s_g.factory_tone != FACTORY_LOOPBACK) {
                    cias_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL);
                }
                break;
            }
            /* OTA in progress: ignore the wake — no event, dialog, or prompt,
               whose CIAS frames could corrupt the OTA transfer on UART2. */
            if (s_g.ota_running) {
                joyinside_log_warn(TAG, "OTA in progress, ignoring wake");
                break;
            }
            if (!s_g.wake_enable) {
                cias_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL);
                break;
            }
            /* Prox wakeup: new US673 firmware carries the wake-word energy RMS
               as a 4-byte float32 payload; old fw sends len=0 -> invalid. */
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
            drv_us673_encode_reset();
            break;
        case BYLE_CODEC_PCM_MIDDLE: {
            if (s_g.ota_running) {
                break;
            }
            /* Loopback: raw mic PCM goes straight to the play ring, bypassing
               the dialog gating below. */
            if (s_g.factory_tone == FACTORY_LOOPBACK) {
                xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
                play_ring_write(data, len);
                play_serve_get_locked();   /* flush back immediately if a GET is parked */
                xSemaphoreGive(s_g.play_mutex);
                break;
            }
            if (len > ENCODE_DATA_MAX_LEN) {
                break;
            }
            /* Drop uplink until a dialog session is active (mic left open across restart). */
            if (!cb_chat_active()) {
                break;
            }
            /* Half-duplex: drop uplink from ASR-final until the reply finishes. */
            if (!s_g.multi_dialogue && s_g.cloud.hd_block) {
                break;
            }
            /* Single-turn: suppress MIC uplink while any local prompt owns the player. */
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
            break;
        case BYLE_CODEC_SEND_ASR_TIMEOUT:
            if (!s_g.ota_running && s_cb.on_offline_asr_timeout) {
                s_cb.on_offline_asr_timeout(s_cb.ctx);
            }
            break;
        case BYLE_CODEC_CIAS_SEND_KEY_WORD:
            if (!s_g.ota_running && s_cb.on_offline_keyword && data && len > 0) {
                joyinside_log_info(TAG, "Offline keyword: %.*s", (int)len, (const char *)data);
                s_cb.on_offline_keyword(data, len, s_cb.ctx);
            }
            break;
        case BYLE_CODEC_PLAY_DATA_GET:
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
            if (!s_g.ota_running) {
                engine_post(PM_TTS_END, 0, 0, NULL, 0);
            }
            break;
        case BYLE_CODEC_CIAS_AUDIO_SYS_READY:
            if (s_g.audio_ready_sem) {
                xSemaphoreGive(s_g.audio_ready_sem);
            }
            break;
        case BYLE_CODEC_CIAS_GET_VERSION:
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
        case 0x050C: { /* US673 AT-version report "2.0.9" (only sent by byle_codec_init) */
            bool restarted = false;
            if (s_g.version_query_pending) {
                s_g.version_query_pending = false;   /* boot handshake: expected */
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
            if (s_ota_frame_cb && (cmd & 0xFF00) == 0x0500) {
                s_ota_frame_cb(cmd, data, len, s_ota_frame_ctx);
            }
            break;
    }
}

static void cias_frame_feed(const uint8_t *buf, int len)
{
    int i = 0;
    while (i < len) {
        switch (s_g.parse.state) {
            case PARSE_STATE_MAGIC:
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
    (void)arg;
    uint8_t *rx_buf = app_mem_alloc(CIAS_UART_BUF_SIZE);
    if (!rx_buf) {
        joyinside_log_err(TAG, "RX task: OOM for rx buffer");
        vTaskDelete(NULL);
        return;
    }
    while (s_g.running) {
        int len = uart_read_bytes(CIAS_UART_NUM, rx_buf, CIAS_UART_BUF_SIZE, pdMS_TO_TICKS(10));
        if (s_bridge_active) {
            /* Bridged: forward raw UART2 bytes to the host sink, no parsing;
               restart after ~30 s without byte activity. */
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

/* ── power control ───────────────────────────────────────────────────────── */

static void us673_power_gpio_init(void)
{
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
    gpio_hold_dis(US673_POWER_PIN);
    us673_power_gpio_init();
    gpio_set_level(US673_POWER_PIN, 0);   /* low = on */
}

void drv_us673_power_off(void)
{
    us673_power_gpio_init();
    gpio_set_level(US673_POWER_PIN, 1);   /* high = off */
    gpio_hold_en(US673_POWER_PIN);
    gpio_deep_sleep_hold_en();
}
