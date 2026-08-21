#include "drv_us673.h"

#include <string.h>
#include <stdio.h>
#include <stdarg.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"

#include "joyinside_log.h"
#include "esp_log.h"      /* bridge_enter silences ESP-IDF logging so no log bytes leak into the CIAS stream */
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "driver/uart.h"
#include "driver/gpio.h"

#include "app_mem.h"
#include "app_task.h"
#include "app_task_prio.h"

/* ── CIAS wire protocol (US673) ──────────────────────────────────────────── */
#define CIAS_UART_NUM           UART_NUM_2
#define CIAS_UART_TX_PIN        17
#define CIAS_UART_RX_PIN        18
#define CIAS_UART_BAUD          1000000
#define CIAS_UART_BUF_SIZE      2048

#define CIAS_STANDARD_MAGIC     0x5A5AA5A5   /* on wire little-endian: A5 A5 5A 5A */
#define CIAS_MAX_DATA_LEN       DRV_US673_FEED_MAX_LEN   /* public single source of truth (1024) */
#define CIAS_FRAME_BUF_LEN      (CIAS_MAX_DATA_LEN + 16 + 16)
#define PLAY_DATA_MAX_LEN       DRV_US673_FEED_MAX_LEN
#define ENCODE_DATA_MAX_LEN     256

#define PLAY_RING_BUF_SIZE      DRV_US673_PLAY_RING_BYTES   /* public single source of truth (drv_us673.h) */
#define PROMPT_BUF_SIZE         (32 * 1024)
#define PROMPT_PATH_MAX         96
#define ENCODE_DATA_QUEUE_LEN   50
#define CIAS_TX_QUEUE_LEN       8
#define PROMPT_QUEUE_LEN        4

#define PROMPT_START_GET_WAIT_MS  1200
#define PROMPT_STOP_WAIT_MS       1200
#define PROMPT_DRAIN_WAIT_MS      10000
#define PROMPT_START_RETRY        3
#define CODEC_HANG_TIMEOUTS       6

#define CIAS_DEC_TYPE_MP3       0x00000001
#define CIAS_ENC_TYPE_OPUS      0x00100000
#define CIAS_DEC_TYPE_PCM       0x00000100   /* AUDIO_CODING_PCM: factory tone/loopback (16 kHz/16-bit mono) */

/* Factory audio test modes (drv_us673_factory_audio) */
#define FACTORY_TONE_OFF        0
#define FACTORY_TONE_1KHZ       1
#define FACTORY_TONE_SILENCE    2
#define FACTORY_LOOPBACK        3   /* MIC->SPK loopback (raw PCM passthrough) */

/* Fill-data types */
#define DEF_FILL   0x12345678
#define MP3_FILL   0x12345688

/* Commands used by this driver (subset of the full CIAS command set) */
#define BYLE_CODEC_WAKE_UP                  0x0102
#define BYLE_CODEC_PCM_MIDDLE               0x0105
#define BYLE_CODEC_PCM_FINISH               0x0106
#define BYLE_CODEC_VAD_START                0x0108
#define BYLE_CODEC_VAD_END                  0x0103
#define BYLE_CODEC_EXIT_WAKE_UP             0x0109
#define BYLE_CODEC_SET_ENTER_WAKE_UP        0x0114
#define BYLE_CODEC_SET_AUDIO_VOLUME         0x0117
#define BYLE_CODEC_SET_ENC_TYPE             0x011D
#define BYLE_CODEC_SET_DEC_TYPE             0x011E
#define BYLE_CODEC_SET_WAKE_ENABLE          0x0121
#define BYLE_CODEC_SET_MIC_AEC_GAIN         0x0122
#define BYLE_CODEC_SEND_ASR_TIMEOUT         0x0120
#define BYLE_CODEC_CIAS_SEND_KEY_WORD       0x0309
#define BYLE_CODEC_NET_PLAY_START_CODEC     0x0201
#define BYLE_CODEC_PLAY_DATA_GET            0x020a
#define BYLE_CODEC_PLAY_DATA_RECV           0x020b
#define BYLE_CODEC_PLAY_DATA_END            0x020c
#define BYLE_CODEC_PLAY_TTS_END             0x020d
#define BYLE_CODEC_INTERRUPT_TTS_PLAY       0x0217
#define BYLE_CODEC_CIAS_GET_VERSION         0x0516
#define BYLE_CODEC_CIAS_AUDIO_SYS_READY     0x0601

/* Suppress high-frequency OTA data frames from cias_log_frame; the OTA state
   machine already logs progress. START/FINISH/SUCCESS/FAIL frames are kept. */
#define BYLE_CODEC_OTA_DATA                 0x0502   /* TX: firmware data packet */
#define BYLE_CODEC_OTA_DATA_OK              0x0514   /* RX: per-packet ack */

#pragma pack(1)
typedef struct {
    uint32_t magic;
    uint16_t checksum;
    uint16_t type;
    uint16_t len;
    uint16_t version;
    uint32_t fill_data;
} cias_head_t;
#pragma pack()

/* PROMPT_* states are contiguous so play_is_prompt() tests "prompt active". */
typedef enum {
    PLAY_IDLE = 0,
    PLAY_CLOUD,
    PLAY_PROMPT_STOP,
    PLAY_PROMPT_FEED,
    PLAY_PROMPT_DRAIN,
} play_state_t;

static inline bool play_is_prompt(play_state_t s) { return s >= PLAY_PROMPT_STOP; }

enum { PARSE_STATE_MAGIC = 0, PARSE_STATE_HEADER, PARSE_STATE_DATA };

typedef struct { int len; uint8_t data[ENCODE_DATA_MAX_LEN]; } encode_packet_t;
typedef struct {
    uint16_t total_len;
    bool ota_allowed;
    bool owner_guarded;
    uint32_t owner_gen;
    uint8_t frame[CIAS_FRAME_BUF_LEN];
} cias_tx_frame_t;
typedef struct {
    uint32_t owner_gen;
    bool took_book;
    uint32_t takeover_id;
    char path[PROMPT_PATH_MAX];
} prompt_request_t;

#define CLOUD_DRAIN_WDT_US      (25 * 1000 * 1000)
#define CIAS_BOOK_PREBUF_MAX_HOLD_US     (20 * 1000 * 1000)  /* 降级起播上限；US673 GET 看门狗约 31 秒 */
#define BOOK_SILENCE_FRAMES     3
#define BOOK_MP3_FRAME_MAX      2048    /* frame-length cap (covers 320kbps/44.1k = 1045B); sil buffer sized to this */
#define BOOK_LEAD_SCAN_MAX      4096    /* stream-head frame-pair scan window (cross-feed accumulate) */
#define PROMPT_SILENCE_FRAMES   3
#define US673_POWER_PIN         GPIO_NUM_9

static const char *TAG = "drv_us673";

static struct {
    bool running;
    volatile bool chat_active;   /* dialog-session state pushed via drv_us673_set_chat_active; RX hot path reads unlocked */
    volatile bool wake_enable;   /* mic/wake-enable SoT (audio_enable); set via drv_us673_set_wake_enable, read unlocked */
    volatile bool ota_running;   /* OTA-in-progress; suppresses wake+prompt so their frames
                                    can't interleave with the OTA stream on UART2. RX reads unlocked. */
    volatile bool multi_dialogue; /* full-duplex? SoT; seeded from config cb at init, drv_us673_set_multi_dialogue mutates, RX reads unlocked */
    volatile bool  wake_rms_valid; /* 0x0102 carried a wake-energy RMS (prox wakeup) */
    float          wake_rms;       /* wake-word energy RMS, normalized 0..1 */

    struct {
        uint8_t     buf[CIAS_FRAME_BUF_LEN];
        uint16_t    index;
        uint8_t     state;
        cias_head_t header;
    } parse;

    QueueHandle_t tx_queue;
    QueueHandle_t encode_queue;
    SemaphoreHandle_t tx_mutex;

    SemaphoreHandle_t play_mutex;
    volatile play_state_t play;   /* RX hot path reads unlocked for prompt uplink gating */
    bool play_started;
    /* US673 restart detection: the RX path flags an unsolicited boot sequence
       (0x050C outside the version-query handshake) as a mid-session restart. */
    volatile bool version_query_pending;   /* 0x0516 handshake in progress */
    volatile bool us673_restarted;         /* one-shot; cleared by set_book/restart_pending */
    volatile bool wake_pending;            /* set in RX before async wake event; cleared by owner reset */
    /* Ownership generation: reset_owner bumps owner_gen on barge-in; a round
       snapshots round_gen when it takes the channel. play_reset clears the
       ring only while round_gen == owner_gen, so stale resets are no-ops. */
    volatile uint32_t owner_gen;
    uint32_t round_gen;
    struct { uint8_t *buf; int head; int tail; int used; } ring;
    uint8_t *send_scratch;
    struct { int in, out, drops; } stat;
    struct {
        bool tts_done;
        bool book_eof;       /* audiobook body fully queued (set by book_all_sent only) */
        bool end_sent;
        bool parked_get;
        bool hd_block;
        bool underrun;
        bool drain_timed_out;
        bool is_book;
        bool book_lead_pending;
        int  book_skip;          /* remaining ID3v2 tag bytes to skip (cross-feed) */
        bool prebuffering;
        int  prebuffer_target;       /* playable-byte gate owned by ESP32; US673 only has a 40KB decoder cbuffer */
        int64_t prebuf_since;        /* first parked-GET time (us) during prebuffer; 0 = sentinel */
        bool followup_mic;
        bool prompt_follow_feed;   /* 提示音播放期间云 TTS 已写入 ring:播完可无缝续播,否则清残留防空流 */
    } cloud;
    struct { int no_ack; bool reported; } hang;
    esp_timer_handle_t drain_wdt;
    esp_timer_handle_t prebuf_timer;
    /* Factory audio test state (play_mutex-protected); tone != OFF makes the
       GET path generate/loop PCM and suppress wake reporting. */
    int factory_tone;
    int factory_phase;
    bool factory_transition;

    struct { uint8_t *buf; int len; int read; } prompt;

    SemaphoreHandle_t audio_ready_sem;
    SemaphoreHandle_t prompt_stop_sem;
    SemaphoreHandle_t prompt_done_sem;
    SemaphoreHandle_t prompt_get_sem;
    SemaphoreHandle_t prompt_idle_sem;
    QueueHandle_t     prompt_queue;
    SemaphoreHandle_t prompt_arb_mutex;
    uint32_t          prompt_takeover_seq;
    uint32_t          prompt_takeover_active;
    int               prompt_takeover_pending;
    int               prompt_pending;

    TaskHandle_t rx_task;
    TaskHandle_t prompt_task;
    TaskHandle_t tx_task;
} s_g;

static drv_us673_config_t s_cb;
static drv_us673_prompt_takeover_cb_t s_prompt_takeover_cb;
static drv_us673_prompt_done_cb_t s_prompt_done_cb;
static void *s_prompt_cb_ctx;
static portMUX_TYPE s_restart_mux = portMUX_INITIALIZER_UNLOCKED;

/* US673 OTA frame bridge (registered by iot_us673_ota; see drv_us673.h). */
static drv_us673_ota_frame_cb_t s_ota_frame_cb;
static void                    *s_ota_frame_ctx;

/* Local-flash bridge: raw byte pipe PC<->US673 (see drv_us673.h). Flags are
   volatile: written by any task, read on the RX task hot path. */
#define BRIDGE_IDLE_TIMEOUT_US  (30 * 1000000)   /* 30 s: covers US673 FINISH/bank-swap silence */
/* PC sends this 8-byte magic after OTA to exit the bridge in sync with us. */
static const uint8_t BRIDGE_EXIT_MAGIC[8] = {0x5E, 0x71, 0x3D, 0xB0, 0x0B, 0xE1, 0x17, 0x99};
static volatile bool     s_bridge_active;
static volatile int64_t  s_bridge_last_us;
static uint8_t           s_bridge_exit_match;   /* matched exit-magic prefix len, kept across calls (split-safe) */
static drv_us673_host_sink_cb_t s_bridge_host_sink;

static bool cb_audio_enabled(void)  { return s_cb.audio_enabled  ? s_cb.audio_enabled(s_cb.ctx)  : true; }
static bool cb_chat_active(void)    { return s_g.chat_active ? true : (s_cb.chat_active ? s_cb.chat_active(s_cb.ctx) : false); }
static bool cb_multi_dialogue(void) { return s_cb.multi_dialogue ? s_cb.multi_dialogue(s_cb.ctx) : true; }
static bool cias_queue_mic_stop(bool ota_allowed);
static bool play_serve_get_locked(void);
static void prompt_cancel_queued(void);

void drv_us673_set_chat_active(bool active)
{
    s_g.chat_active = active;
}

bool drv_us673_is_multi_dialogue(void)
{
    return s_g.multi_dialogue;
}

void drv_us673_set_multi_dialogue(bool multi)
{
    s_g.multi_dialogue = multi;
    joyinside_log_info(TAG, "dialogue mode -> %s", multi ? "multi-turn(full-duplex)" : "single-turn(half-duplex)");
}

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

static bool cias_send_ex(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf, bool ota_allowed)
{
    if (!s_g.running || s_bridge_active) {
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
        pkt.owner_gen = s_g.owner_gen;
    }

    /* Non-blocking: retryable play/OTA data is re-requested by the peer; OTA
       takeover empties the queue before its boundary commands are enqueued. */
    if (xQueueSend(s_g.tx_queue, &pkt, 0) != pdTRUE) {
        joyinside_log_warn(TAG, "TX queue full, dropped frame cmd=0x%04X", cmd);
        return false;
    }
    return true;
}

static bool cias_send_control_wait(uint16_t cmd, TickType_t wait_ticks)
{
    if (!s_g.running || s_bridge_active || s_g.ota_running || !s_g.tx_queue) {
        return false;
    }
    cias_tx_frame_t pkt = {0};
    cias_head_t *head = (cias_head_t *)pkt.frame;
    head->magic = CIAS_STANDARD_MAGIC;
    head->type = cmd;
    head->version = 0x01;
    head->fill_data = DEF_FILL;
    pkt.total_len = sizeof(cias_head_t);
    pkt.owner_guarded = true;
    pkt.owner_gen = s_g.owner_gen;
    return xQueueSend(s_g.tx_queue, &pkt, wait_ticks) == pdTRUE;
}

static bool cias_send_owner_control(uint16_t cmd, uint32_t owner_gen)
{
    if (!s_g.running || s_bridge_active || s_g.ota_running || !s_g.tx_queue) {
        return false;
    }
    cias_tx_frame_t pkt = {0};
    cias_head_t *head = (cias_head_t *)pkt.frame;
    head->magic = CIAS_STANDARD_MAGIC;
    head->type = cmd;
    head->version = 0x01;
    head->fill_data = DEF_FILL;
    pkt.total_len = sizeof(cias_head_t);
    pkt.owner_guarded = true;
    pkt.owner_gen = owner_gen;
    return xQueueSend(s_g.tx_queue, &pkt, 0) == pdTRUE;
}

static void cias_send(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf)
{
    (void)cias_send_ex(cmd, fill, len, buf, false);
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

static void cias_tx_task(void *arg)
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
        bool owner_locked = false;
        if (pkt.owner_guarded) {
            xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
            owner_locked = true;
        }
        if (!s_g.running) {
            if (owner_locked) {
                xSemaphoreGive(s_g.play_mutex);
            }
            xSemaphoreGive(s_g.tx_mutex);
            break;
        }
        cias_head_t *h = (cias_head_t *)pkt.frame;
        if (s_bridge_active || (s_g.ota_running && !pkt.ota_allowed) ||
            (pkt.owner_guarded && pkt.owner_gen != s_g.owner_gen)) {
            if (owner_locked) {
                xSemaphoreGive(s_g.play_mutex);
            }
            xSemaphoreGive(s_g.tx_mutex);
            continue;
        }
        uart_write_bytes(CIAS_UART_NUM, pkt.frame, pkt.total_len);
        if (owner_locked) {
            xSemaphoreGive(s_g.play_mutex);
        }
        xSemaphoreGive(s_g.tx_mutex);
        if (h->type != BYLE_CODEC_PLAY_DATA_RECV && h->type != BYLE_CODEC_OTA_DATA) {
            cias_log_frame("TX", h->type, pkt.frame + sizeof(cias_head_t), h->len);
        }
    }
    vTaskDelete(NULL);
}

void drv_us673_set_volume(uint8_t volume_100)
{
    if (volume_100 > 100) {
        joyinside_log_warn(TAG, "Set volume: %d out of range (max 100)", volume_100);
        return;
    }
    cias_send(BYLE_CODEC_SET_AUDIO_VOLUME, DEF_FILL, 1, &volume_100);
}

void drv_us673_set_mic_aec_gain(uint8_t mic_gain, uint8_t aec_gain)
{
    /* US673 ADC MIC gain: 0(-8dB)~19(30dB), step 2dB, level 4=0dB. Clamp to range. */
    if (mic_gain > 19) {
        joyinside_log_warn(TAG, "Set mic gain: %d out of range (max 19)", mic_gain);
        mic_gain = 19;
    }
    if (aec_gain > 19) {
        joyinside_log_warn(TAG, "Set aec gain: %d out of range (max 19)", aec_gain);
        aec_gain = 19;
    }
    uint8_t payload[2] = { mic_gain, aec_gain };
    cias_send(BYLE_CODEC_SET_MIC_AEC_GAIN, DEF_FILL, 2, payload);
}

/* ── ring buffer (all callers hold play_mutex) ───────────────────────────── */

static void play_ring_reset(void)
{
    s_g.ring.head = 0;
    s_g.ring.tail = 0;
    s_g.ring.used = 0;
}

static void play_ring_write(const uint8_t *data, int len)
{
    if (s_g.ring.used + len > PLAY_RING_BUF_SIZE) {
        int discard = s_g.ring.used + len - PLAY_RING_BUF_SIZE;
        s_g.ring.tail = (s_g.ring.tail + discard) % PLAY_RING_BUF_SIZE;
        s_g.ring.used -= discard;
        s_g.stat.drops++;
        joyinside_log_warn(TAG, "Play ring overflow, discarded %d bytes", discard);
    }
    int first = PLAY_RING_BUF_SIZE - s_g.ring.head;
    if (first >= len) {
        memcpy(s_g.ring.buf + s_g.ring.head, data, len);
    } else {
        memcpy(s_g.ring.buf + s_g.ring.head, data, first);
        memcpy(s_g.ring.buf, data + first, len - first);
    }
    s_g.ring.head = (s_g.ring.head + len) % PLAY_RING_BUF_SIZE;
    s_g.ring.used += len;
}

static int play_ring_peek(uint8_t *buf, int max_len)
{
    if (s_g.ring.used == 0) {
        return 0;
    }
    int read_len = s_g.ring.used > max_len ? max_len : s_g.ring.used;
    int first = PLAY_RING_BUF_SIZE - s_g.ring.tail;
    if (first >= read_len) {
        memcpy(buf, s_g.ring.buf + s_g.ring.tail, read_len);
    } else {
        memcpy(buf, s_g.ring.buf + s_g.ring.tail, first);
        memcpy(buf + first, s_g.ring.buf, read_len - first);
    }
    return read_len;
}

static void play_ring_drop(int len)
{
    if (len > s_g.ring.used) {
        len = s_g.ring.used;
    }
    s_g.ring.tail = (s_g.ring.tail + len) % PLAY_RING_BUF_SIZE;
    s_g.ring.used -= len;
}

static void play_ack_timeout_bump(const char *what)
{
    int n;
    bool report = false;
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    n = ++s_g.hang.no_ack;
    if (n >= CODEC_HANG_TIMEOUTS && !s_g.hang.reported) {
        s_g.hang.reported = true;
        report = true;
    }
    xSemaphoreGive(s_g.play_mutex);
    joyinside_log_warn(TAG, "%s (no-ack=%d)", what, n);
    if (report) {
        joyinside_log_err(TAG, "US673 play engine unresponsive: %d consecutive play-acks lost, presumed hung",
                 CODEC_HANG_TIMEOUTS);
    }
}

static void cloud_try_release_uplink(void)
{
    if (s_g.play == PLAY_IDLE && (s_g.cloud.tts_done || s_g.cloud.book_eof) && s_g.cloud.hd_block) {
        s_g.cloud.hd_block = false;
        joyinside_log_info(TAG, "Uplink block cleared: reply done and playback idle");
    }
}

static void drain_wdt_arm_locked(void)
{
    if (!s_g.drain_wdt) {
        return;
    }
    esp_timer_stop(s_g.drain_wdt);
    esp_timer_start_once(s_g.drain_wdt, CLOUD_DRAIN_WDT_US);
}

static void drain_wdt_disarm(void)
{
    if (s_g.drain_wdt) {
        esp_timer_stop(s_g.drain_wdt);
    }
}

static void prebuf_timer_disarm_locked(void)
{
    if (s_g.prebuf_timer) {
        esp_timer_stop(s_g.prebuf_timer);
    }
}

static void prebuf_timer_arm_locked(void)
{
    if (!s_g.prebuf_timer) {
        return;
    }
    esp_timer_stop(s_g.prebuf_timer);
    if (esp_timer_start_once(s_g.prebuf_timer, CIAS_BOOK_PREBUF_MAX_HOLD_US) != ESP_OK) {
        joyinside_log_warn(TAG, "Audiobook prebuffer timer start failed");
    }
}

static void play_retry_arm_locked(void)
{
    if (!s_g.prebuf_timer) {
        return;
    }
    esp_timer_stop(s_g.prebuf_timer);
    esp_timer_start_once(s_g.prebuf_timer, 200 * 1000);
}

static void prebuf_timer_cb(void *arg)
{
    (void)arg;
    if (!s_g.play_mutex || xSemaphoreTake(s_g.play_mutex, pdMS_TO_TICKS(200)) != pdTRUE) {
        if (s_g.prebuf_timer) {
            esp_timer_start_once(s_g.prebuf_timer, 200 * 1000);
        }
        return;
    }
    bool retry = false;
    bool owner_current = s_g.play == PLAY_PROMPT_FEED ||
                         s_g.round_gen == s_g.owner_gen;
    if (s_g.cloud.parked_get && owner_current &&
        (s_g.play == PLAY_PROMPT_FEED || s_g.play == PLAY_CLOUD)) {
        retry = !play_serve_get_locked() && s_g.cloud.parked_get;
    }
    if (retry) {
        play_retry_arm_locked();
    }
    xSemaphoreGive(s_g.play_mutex);
}

static int mp3_frame_len(const uint8_t *h)
{
    if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0) {
        return 0;
    }
    int ver = (h[1] >> 3) & 3;
    int layer = (h[1] >> 1) & 3;
    int bri = (h[2] >> 4) & 0xF;
    int sri = (h[2] >> 2) & 3;
    int pad = (h[2] >> 1) & 1;
    if (ver == 1 || layer != 1 || bri == 0 || bri == 15 || sri == 3) {
        return 0;
    }
    static const int br1[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
    static const int br2[16] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
    static const int sr1[4] = {44100, 48000, 32000, 0};
    static const int sr2[4] = {22050, 24000, 16000, 0};
    static const int sr25[4] = {11025, 12000, 8000, 0};
    int br = (ver == 3 ? br1[bri] : br2[bri]) * 1000;
    int sr = (ver == 3 ? sr1[sri] : (ver == 2 ? sr2[sri] : sr25[sri]));
    if (br == 0 || sr == 0) {
        return 0;
    }
    int coef = (ver == 3) ? 144 : 72;
    return coef * br / sr + pad;
}

/* 1 kHz sine lookup (16 kHz/16-bit mono); phase runs across frames. */
static const int16_t FACTORY_SINE_1K_16K[16] = {
    0, 12540, 23170, 30274, 32767, 30274, 23170, 12540,
    0, -12540, -23170, -30274, -32767, -30274, -23170, -12540,
};

/* Stream-head scan window (play_mutex held); reset by set_book/book_recover. */
static uint8_t book_lead_buf[BOOK_LEAD_SCAN_MAX];
static int     book_lead_len;

static int factory_fill_pcm(uint8_t *buf, int cap)   /* build one PCM packet, return byte count */
{
    int nsamp = cap / 2;
    int16_t *s = (int16_t *)buf;
    if (s_g.factory_tone == FACTORY_TONE_SILENCE) {
        memset(buf, 0, nsamp * 2);
    } else {
        for (int i = 0; i < nsamp; i++) {
            s[i] = FACTORY_SINE_1K_16K[s_g.factory_phase];
            s_g.factory_phase = (s_g.factory_phase + 1) & 15;
        }
    }
    return nsamp * 2;
}

static bool play_serve_get_locked(void)
{
    if (!s_g.cloud.parked_get) {
        return false;
    }
    /* Factory modes answer each GET on the spot; exclusive with cloud/prompt. */
    if (s_g.factory_tone == FACTORY_LOOPBACK) {
        /* Loopback: feed ring PCM back to the speaker; empty ring keeps parked_get. */
        int n = play_ring_peek(s_g.send_scratch, CIAS_MAX_DATA_LEN);
        if (n > 0 && cias_send_ex(BYLE_CODEC_PLAY_DATA_RECV, MP3_FILL, n,
                                  s_g.send_scratch, false)) {
            play_ring_drop(n);
            s_g.cloud.parked_get = false;
            return true;
        }
        return false;
    }
    if (s_g.factory_tone) {   /* 1 kHz / silence: generate on the fly */
        int n = factory_fill_pcm(s_g.send_scratch, CIAS_MAX_DATA_LEN);
        if (!cias_send_ex(BYLE_CODEC_PLAY_DATA_RECV, MP3_FILL, n,
                          s_g.send_scratch, false)) {
            return false;
        }
        s_g.cloud.parked_get = false;
        return true;
    }
    /* US673 always requests 1024 bytes; cap at CIAS_MAX_DATA_LEN. */
    int req = CIAS_MAX_DATA_LEN;
    int send_len = 0;
    bool send_end = false;
    bool ring_data = false;

    if (s_g.play == PLAY_PROMPT_FEED) {
        int remain = s_g.prompt.len - s_g.prompt.read;
        if (remain > 0) {
            int prompt_len = remain > req ? req : remain;
            memcpy(s_g.send_scratch, s_g.prompt.buf + s_g.prompt.read, prompt_len);
            if (!cias_send_ex(BYLE_CODEC_PLAY_DATA_RECV, MP3_FILL, prompt_len,
                              s_g.send_scratch, false)) {
                play_retry_arm_locked();
                return false;
            }
            s_g.cloud.parked_get = false;
            s_g.prompt.read += prompt_len;
            if (s_g.prompt.read >= s_g.prompt.len &&
                cias_send_ex(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL, false)) {
                s_g.play = PLAY_PROMPT_DRAIN;
            }
            return true;
        }
        if (cias_send_ex(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL, false)) {
            s_g.cloud.parked_get = false;
            s_g.play = PLAY_PROMPT_DRAIN;
            return true;
        }
        play_retry_arm_locked();
        return false;
    } else if (s_g.play == PLAY_CLOUD) {
        if (s_g.cloud.prebuffering) {
            /* 0x0201 establishes the stream; audible start is gated here by
               keeping US673's GET parked until ESP32 owns enough playable MP3. */
            if (s_g.cloud.prebuf_since == 0) {
                s_g.cloud.prebuf_since = esp_timer_get_time();
                prebuf_timer_arm_locked();
            }
            int target = s_g.cloud.prebuffer_target > 0
                       ? s_g.cloud.prebuffer_target : DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES;
            bool full = s_g.ring.used >= target;
            bool held = (esp_timer_get_time() - s_g.cloud.prebuf_since) >= CIAS_BOOK_PREBUF_MAX_HOLD_US;
            bool degraded = held && s_g.ring.used > 0;
            /* tts_done is dialog-round scoped and may be set while the book body
               is still streaming; only book_eof (set at true chapter EOF) may
               end a book stream early. */
            bool src_eof = s_g.cloud.is_book ? s_g.cloud.book_eof : s_g.cloud.tts_done;
            if (!full && !src_eof && !degraded) {
                return false;
            }
            s_g.cloud.prebuffering = false;
            s_g.cloud.prebuf_since = 0;
            prebuf_timer_disarm_locked();
            joyinside_log_info(TAG, "Audiobook prebuffer %s (%d/%d bytes), serving",
                     full ? "ready" : (src_eof ? "EOF" : "timeout-degraded"),
                     s_g.ring.used, target);
        }
        send_len = play_ring_peek(s_g.send_scratch, req);
        if (send_len > 0) {
            ring_data = true;
        /* END only on the source that actually finished: for a book round a
           dialog-round tts_done must never terminate the still-streaming body. */
        } else if (!s_g.cloud.end_sent && (s_g.cloud.is_book ? s_g.cloud.book_eof : s_g.cloud.tts_done)) {
            send_end = true;
        } else if (s_g.cloud.is_book && !s_g.cloud.book_eof && !s_g.cloud.underrun) {
            /* Dialog tts_done is unrelated to an active book body. Only the
               book-scoped EOF may suppress audiobook rebuffering. */
            s_g.cloud.underrun = true;
            s_g.cloud.prebuffering = true;
            s_g.cloud.prebuf_since = 0;   /* re-arm the hold sentinel for the fresh prebuffer */
            joyinside_log_warn(TAG, "Audiobook underrun: empty and chapter not done, rebuffer to %dKB",
                     (s_g.cloud.prebuffer_target > 0 ? s_g.cloud.prebuffer_target
                                                     : DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES) / 1024);
        }
    }
    /* PROMPT_STOP / PROMPT_DRAIN / IDLE: no source, keep parked_get for later. */

    bool served = false;
    if (send_len > 0) {
        if (cias_send_ex(BYLE_CODEC_PLAY_DATA_RECV, MP3_FILL, send_len,
                         s_g.send_scratch, false)) {
            if (ring_data) {
                play_ring_drop(send_len);
                s_g.stat.out += send_len;
                if (s_g.cloud.underrun) {
                    s_g.cloud.underrun = false;
                    joyinside_log_info(TAG, "Audiobook pool recovered (underrun end)");
                }
            }
            s_g.cloud.parked_get = false;
            served = true;
        }
    }
    if (send_end) {
        if (cias_send_ex(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL, false)) {
            if (s_g.play == PLAY_CLOUD) {
                s_g.cloud.end_sent = true;
                drain_wdt_arm_locked();
            }
            s_g.cloud.parked_get = false;
            served = true;
        }
    }
    if (!served && s_g.cloud.parked_get && (send_len > 0 || send_end)) {
        play_retry_arm_locked();
    }
    return served;
}

/* Find a confirmed frame-pair boundary: a sync candidate is trusted only when
   the next header (at sync+frlen) is valid with matching stream-constant
   fields. Returns the first-sync offset, or 0 if unconfirmed. */
static int book_find_frame_pair(const uint8_t *buf, int len, int *out_fs)
{
    int fs = 0;
    while (fs < len - 1) {
        if (!(buf[fs] == 0xFF && (buf[fs + 1] & 0xE0) == 0xE0)) { fs++; continue; }
        if (fs > len - 4) { break; }   /* not enough bytes for a header here */
        int f1 = mp3_frame_len(buf + fs);
        if (f1 <= 0 || f1 > BOOK_MP3_FRAME_MAX) { fs++; continue; }
        /* 2nd header must be visible in-window to cross-validate; else skip. */
        if (fs + f1 + 3 > len) { fs++; continue; }
        const uint8_t *h2 = buf + fs + f1;
        if (h2[0] != 0xFF || (h2[1] & 0xE0) != 0xE0) { fs++; continue; }
        if (mp3_frame_len(h2) <= 0) { fs++; continue; }
        /* Require matching stream-constant fields: ver+layer, sample-rate index. */
        if (((buf[fs + 1] & 0x1E) != (h2[1] & 0x1E)) ||
            ((buf[fs + 2] & 0x0C) != (h2[2] & 0x0C))) { fs++; continue; }
        *out_fs = fs;
        return f1;   /* two self-consistent frames: confirmed real boundary */
    }
    return 0;
}

/* ID3v2 tag length incl. header + optional v2.4 footer; 0 if not ID3v2. */
static int book_id3v2_len(const uint8_t *data, int len)
{
    if (len < 10 || data[0] != 'I' || data[1] != 'D' || data[2] != '3') {
        return 0;
    }
    if (data[3] == 0xFF || data[3] < 2) {
        return 0;
    }
    int size = ((data[6] & 0x7F) << 21) | ((data[7] & 0x7F) << 14) |
               ((data[8] & 0x7F) << 7) | (data[9] & 0x7F);
    int total = 10 + size;
    if (data[5] & 0x10) {
        total += 10;   /* v2.4 footer present */
    }
    return total;
}

/* Stream-head handler (play_mutex held); returns ring bytes written,
   excluding skipped tag bytes. */
static int book_lead_feed(const uint8_t *data, int len)
{
    int written = 0;

    /* 1) Stream head: parse one ID3v2 tag, queue it for skipping. */
    if (s_g.cloud.book_skip == 0 && book_lead_len == 0 && len >= 10) {
        int tag = book_id3v2_len(data, len);
        if (tag > 0) {
            s_g.cloud.book_skip = tag;
            joyinside_log_info(TAG, "Audiobook ID3v2 tag %d bytes, skip", s_g.cloud.book_skip);
        }
    }
    /* 2) Skip tag bytes (may span several feeds). */
    if (s_g.cloud.book_skip > 0) {
        int skip = len > s_g.cloud.book_skip ? s_g.cloud.book_skip : len;
        data += skip;
        len -= skip;
        s_g.cloud.book_skip -= skip;
        if (len == 0) {
            return 0;   /* this feed was all tag */
        }
    }
    /* 3) Accumulate the scan window; on a confirmed pair drop the prefix,
          prepend silence frames, ring the rest. */
    while (s_g.cloud.book_lead_pending && len > 0) {
        int room = BOOK_LEAD_SCAN_MAX - book_lead_len;
        if (room <= 0) {
            /* No pair found in window: feed raw; ai_book self-heal covers it. */
            joyinside_log_warn(TAG, "Audiobook lead scan window exhausted, feed raw");
            play_ring_write(book_lead_buf, book_lead_len);
            written += book_lead_len;
            book_lead_len = 0;
            s_g.cloud.book_lead_pending = false;
            break;
        }
        int n = len > room ? room : len;
        memcpy(book_lead_buf + book_lead_len, data, n);
        book_lead_len += n;
        data += n;
        len -= n;
        int fs = 0;
        int frlen = book_find_frame_pair(book_lead_buf, book_lead_len, &fs);
        if (frlen > 0) {
            /* Drop the prefix so US673 locks onto the silence frame's header. */
            static uint8_t sil[BOOK_MP3_FRAME_MAX];   /* play_mutex held: exclusive */
            memcpy(sil, book_lead_buf + fs, 4);
            memset(sil + 4, 0, frlen - 4);
            for (int i = 0; i < BOOK_SILENCE_FRAMES; i++) {
                play_ring_write(sil, frlen);
                written += frlen;
            }
            play_ring_write(book_lead_buf + fs, book_lead_len - fs);
            written += book_lead_len - fs;
            book_lead_len = 0;
            s_g.cloud.book_lead_pending = false;
        }
    }
    /* 4) Remaining bytes go straight to the ring. */
    if (len > 0) {
        play_ring_write(data, len);
        written += len;
    }
    return written;
}

static void play_data_write(const uint8_t *data, int len, bool require_book)
{
    if (!s_g.ring.buf || len <= 0 || len > PLAY_DATA_MAX_LEN) {
        return;
    }

    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);

    if (s_g.ota_running) {
        xSemaphoreGive(s_g.play_mutex);
        return;
    }
    if (require_book && !s_g.cloud.is_book) {
        xSemaphoreGive(s_g.play_mutex);
        return;
    }

    if (play_is_prompt(s_g.play)) {
        s_g.round_gen = s_g.owner_gen;   /* buffered stream belongs to the current post-wake round */
        play_ring_write(data, len);
        s_g.stat.in += len;
        s_g.cloud.prompt_follow_feed = true;   /* 云 TTS 数据在提示音期间进 ring:播完允许无缝续播 */
        xSemaphoreGive(s_g.play_mutex);
        return;
    }

    s_g.play = PLAY_CLOUD;
    if (s_g.cloud.end_sent) {
        s_g.cloud.end_sent = false;
        s_g.cloud.tts_done = false;
        s_g.cloud.book_eof = false;
        drain_wdt_disarm();
    }
    if (!s_g.play_started) {
        if (cias_send_ex(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL, false)) {
            s_g.play_started = true;
            s_g.round_gen = s_g.owner_gen;   /* this round now owns the channel */
            s_g.stat.in = s_g.stat.out = s_g.stat.drops = 0;
            s_g.cloud.underrun = false;
        }
    }
    if (require_book && s_g.cloud.book_lead_pending) {
        s_g.stat.in += book_lead_feed(data, len);
    } else {
        play_ring_write(data, len);
        s_g.stat.in += len;
    }
    play_serve_get_locked();

    xSemaphoreGive(s_g.play_mutex);
}

void drv_us673_play_feed_book(const uint8_t *data, int len)
{
    if (!s_g.cloud.is_book) {
        return;
    }
    play_data_write(data, len, true);
}

void drv_us673_play_feed(const uint8_t *data, int len)
{
    play_data_write(data, len, false);
}

void drv_us673_play_end(void)
{
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    drain_wdt_disarm();
    prebuf_timer_disarm_locked();
    if (play_is_prompt(s_g.play)) {
        s_g.play_started = false;
        xSemaphoreGive(s_g.play_mutex);
        return;
    }
    joyinside_log_info(TAG, "Play stats: in=%d out=%d drops=%d", s_g.stat.in, s_g.stat.out, s_g.stat.drops);
    s_g.play_started = false;
    bool send_end = (s_g.play == PLAY_CLOUD) && !s_g.cloud.end_sent;
    if (s_g.play == PLAY_CLOUD) {
        s_g.play = PLAY_IDLE;
        cloud_try_release_uplink();
        s_g.cloud.tts_done = false;
        s_g.cloud.book_eof = false;
        s_g.cloud.end_sent = false;
        s_g.cloud.parked_get = false;
    }
    if (send_end) {
        cias_send(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL);
    }
    xSemaphoreGive(s_g.play_mutex);
}

/* Poll GET_VERSION (250 ms, 5 s cap) for ready, then push codec config. */
static void cias_config_after_ready(void)
{
    bool ready = false;
    for (int i = 0; i < 20; i++) {
        xSemaphoreTake(s_g.audio_ready_sem, 0);
        taskENTER_CRITICAL(&s_restart_mux);
        s_g.version_query_pending = true;   /* the next 0x050C belongs to this handshake */
        taskEXIT_CRITICAL(&s_restart_mux);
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

static void factory_transition_end(void)
{
    xSemaphoreTake(s_g.tx_mutex, portMAX_DELAY);
    s_g.factory_transition = false;
    xSemaphoreGive(s_g.tx_mutex);
}

void drv_us673_factory_audio(int mode)
{
    if (!s_g.tx_mutex) {
        return;
    }
    xSemaphoreTake(s_g.tx_mutex, portMAX_DELAY);
    if (s_bridge_active || s_g.ota_running || s_g.factory_transition) {
        xSemaphoreGive(s_g.tx_mutex);
        joyinside_log_warn(TAG, "Factory audio ignored during bridge/OTA/transition");
        return;
    }
    s_g.factory_transition = true;
    xSemaphoreGive(s_g.tx_mutex);

    if (mode == FACTORY_TONE_OFF) {
        /* Off: reset local state, then power-cycle US673 (no clean stop cmd). */
        xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
        s_g.factory_tone     = FACTORY_TONE_OFF;
        s_g.factory_phase    = 0;
        s_g.play             = PLAY_IDLE;
        s_g.play_started     = false;
        s_g.cloud.parked_get = false;
        play_ring_reset();
        xSemaphoreGive(s_g.play_mutex);   /* release before the slow power-cycle */

        joyinside_log_info(TAG, "Factory audio exit: power-cycling US673");
        drv_us673_power_off();
        vTaskDelay(pdMS_TO_TICKS(300));
        drv_us673_power_on();
        vTaskDelay(pdMS_TO_TICKS(500));   /* let US673 boot */
        cias_config_after_ready();        /* re-handshake + push MP3/OPUS config */
        joyinside_log_info(TAG, "Factory audio exit: US673 restarted and reconfigured");
        factory_transition_end();
        return;
    }

    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    /* Common start: reset + switch the speaker to PCM decode (16 kHz/16-bit mono). */
    s_g.factory_phase    = 0;
    s_g.play             = PLAY_IDLE;   /* not a cloud round; GET served by the factory branch */
    s_g.play_started     = false;
    s_g.cloud.parked_get = false;
    play_ring_reset();
    uint8_t cfg[12] = {0};
    uint32_t pcm = CIAS_DEC_TYPE_PCM;
    uint32_t sr  = 16000;
    memcpy(cfg,     &pcm, 4);
    memcpy(cfg + 4, &sr,  4);   /* bit_rate stays 0: US673 PCM is 16-bit mono */
    cias_send(BYLE_CODEC_SET_DEC_TYPE, DEF_FILL, sizeof(cfg), cfg);

    if (mode == FACTORY_LOOPBACK) {
        /* Loopback: ENTER_WAKE_UP starts mic capture; mic PCM (PCM_MIDDLE)
           goes to the ring and is read back on GET. */
        s_g.factory_tone = FACTORY_LOOPBACK;
        memset(cfg, 0, sizeof(cfg));
        memcpy(cfg,     &pcm, 4);
        memcpy(cfg + 4, &sr,  4);
        cias_send(BYLE_CODEC_SET_ENC_TYPE, DEF_FILL, sizeof(cfg), cfg);
        cias_send(BYLE_CODEC_SET_ENTER_WAKE_UP, DEF_FILL, 0, NULL);   /* start mic capture */
        cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
        xSemaphoreGive(s_g.play_mutex);
        joyinside_log_info(TAG, "Factory MIC->SPK loopback started");
        factory_transition_end();
        return;
    }

    /* 1 kHz / silence */
    s_g.factory_tone = (mode == FACTORY_TONE_SILENCE) ? FACTORY_TONE_SILENCE : FACTORY_TONE_1KHZ;
    cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
    xSemaphoreGive(s_g.play_mutex);
    joyinside_log_info(TAG, "Factory audio started: %s",
             s_g.factory_tone == FACTORY_TONE_1KHZ ? "1kHz" : "silence");
    factory_transition_end();
}

void drv_us673_play_reset(void)
{
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    /* Owner-guarded: clear the ring only while this round still owns the
       channel (round_gen == owner_gen); a stale reset that crossed a
       barge-in no-ops instead of wiping a newer round's buffer. */
    if (s_g.play == PLAY_CLOUD && s_g.round_gen == s_g.owner_gen) {
        play_ring_reset();
    } else if (s_g.round_gen != s_g.owner_gen) {
        joyinside_log_warn(TAG, "play_reset ignored: stale round (play=%d round_gen=%u owner_gen=%u)",
                 (int)s_g.play, (unsigned)s_g.round_gen, (unsigned)s_g.owner_gen);
    } else {
        joyinside_log_debug(TAG, "play_reset no-op: channel idle (play=%d)", (int)s_g.play);
    }
    xSemaphoreGive(s_g.play_mutex);
}

bool drv_us673_book_force_end(void)
{
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    if (!s_g.cloud.is_book || s_g.play != PLAY_CLOUD ||
        s_g.round_gen != s_g.owner_gen) {
        xSemaphoreGive(s_g.play_mutex);
        return false;
    }
    bool need_end = !s_g.cloud.end_sent;
    if (need_end && !cias_send_control_wait(BYLE_CODEC_PLAY_DATA_END,
                                             pdMS_TO_TICKS(100))) {
        xSemaphoreGive(s_g.play_mutex);
        joyinside_log_warn(TAG, "Book force-end deferred: END queue remained full");
        return false;
    }
    play_ring_reset();
    drain_wdt_disarm();
    prebuf_timer_disarm_locked();
    s_g.play = PLAY_IDLE;
    s_g.play_started = false;
    s_g.cloud.is_book = false;
    s_g.cloud.prebuffering = false;
    s_g.cloud.prebuf_since = 0;
    s_g.cloud.parked_get = false;
    s_g.cloud.underrun = false;
    s_g.cloud.tts_done = false;
    s_g.cloud.book_eof = false;
    s_g.cloud.end_sent = false;
    s_g.cloud.hd_block = false;
    xSemaphoreGive(s_g.play_mutex);
    return true;
}

/* Restart the play engine mid-round: re-run the prompt handshake so a jammed
   decoder re-locks from a fresh 0x0201. Pre-check (locked): only while the
   book round owns the channel; post-check detects a prompt/wake takeover. */
bool drv_us673_book_recover(void)
{
    bool ok = false;
    uint32_t recover_gen = 0;
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    if (s_g.cloud.is_book && s_g.play == PLAY_CLOUD &&
        s_g.round_gen == s_g.owner_gen) {
        recover_gen = s_g.owner_gen;
        s_g.play = PLAY_IDLE;
        s_g.play_started = false;
        play_ring_reset();
        drain_wdt_disarm();
        prebuf_timer_disarm_locked();
        s_g.cloud.parked_get = false;
        s_g.cloud.end_sent = false;
        s_g.cloud.tts_done = false;
        s_g.cloud.book_eof = false;
        s_g.cloud.underrun = false;
        s_g.cloud.prebuffering = true;   /* re-arm: re-prebuffer before serving */
        s_g.cloud.prebuf_since = 0;
        s_g.cloud.book_skip = 0;         /* re-parse the stream head (ID3v2 tag) */
        book_lead_len = 0;
        s_g.cloud.book_lead_pending = true;
        ok = true;
    }
    xSemaphoreGive(s_g.play_mutex);
    if (!ok) {
        joyinside_log_warn(TAG, "book recover skipped: channel not held by book (play=%d gen=%u/%u)",
                 (int)s_g.play, (unsigned)s_g.round_gen, (unsigned)s_g.owner_gen);
        return false;
    }

    joyinside_log_info(TAG, "book recover: restarting US673 play engine");
    xSemaphoreTake(s_g.prompt_stop_sem, 0);
    cias_send_owner_control(BYLE_CODEC_INTERRUPT_TTS_PLAY, recover_gen);
    if (xSemaphoreTake(s_g.prompt_stop_sem, pdMS_TO_TICKS(400)) != pdTRUE) {
        joyinside_log_warn(TAG, "book recover: no TTS end ack, start anyway");
    }
    bool started = false;
    for (int attempt = 0; attempt < PROMPT_START_RETRY; attempt++) {
        xSemaphoreTake(s_g.prompt_get_sem, 0);
        xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
        bool current = s_g.cloud.is_book && s_g.owner_gen == recover_gen;
        bool start_queued = current &&
            cias_send_owner_control(BYLE_CODEC_NET_PLAY_START_CODEC, recover_gen);
        if (start_queued) {
            s_g.play = PLAY_CLOUD;
            s_g.play_started = true;
            s_g.round_gen = recover_gen;
        }
        xSemaphoreGive(s_g.play_mutex);
        if (!current) {
            break;
        }
        if (!start_queued) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        if (xSemaphoreTake(s_g.prompt_get_sem, pdMS_TO_TICKS(PROMPT_START_GET_WAIT_MS)) == pdTRUE) {
            started = true;
            break;
        }
        joyinside_log_warn(TAG, "book recover: START got no GET, resending START (attempt %d)", attempt + 1);
    }
    /* Post-check (locked): if a prompt/wake took the channel, report failure. */
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    ok = started && s_g.play == PLAY_CLOUD &&
         s_g.round_gen == recover_gen && s_g.owner_gen == recover_gen;
    xSemaphoreGive(s_g.play_mutex);
    if (!ok) {
        joyinside_log_warn(TAG, "book recover: handshake %s but channel taken over, give up",
                 started ? "ok" : "failed");
    } else {
        joyinside_log_info(TAG, "book recover: play engine restarted");
    }
    return ok;
}

void drv_us673_set_book(bool is_book)
{
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    prebuf_timer_disarm_locked();
    s_g.cloud.is_book = is_book;
    s_g.cloud.prebuffering = is_book;
    s_g.cloud.prebuffer_target = is_book ? DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES : 0;
    s_g.cloud.prebuf_since = 0;   /* re-arm hold sentinel */
    s_g.cloud.book_lead_pending = is_book;
    s_g.cloud.book_skip = 0;          /* re-arm lead scan for the fresh stream head */
    book_lead_len = 0;
    if (is_book) {
        s_g.cloud.drain_timed_out = false;
    }
    if (!is_book) {
        s_g.cloud.underrun = false;
    }
    if (is_book) {
        s_g.cloud.followup_mic = false;
        s_g.cloud.prompt_follow_feed = false;
        taskENTER_CRITICAL(&s_restart_mux);
        s_g.us673_restarted = false;   /* fresh book round: forget a stale restart record */
        taskEXIT_CRITICAL(&s_restart_mux);
    }
    xSemaphoreGive(s_g.play_mutex);
}

void drv_us673_set_book_prebuffer_bytes(int bytes)
{
    if (bytes <= 0) {
        bytes = DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES;
    } else if (bytes > DRV_US673_PLAY_RING_HIGH_WATER_BYTES) {
        bytes = DRV_US673_PLAY_RING_HIGH_WATER_BYTES;
    }
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    if (s_g.cloud.is_book) {
        s_g.cloud.prebuffer_target = bytes;
    }
    xSemaphoreGive(s_g.play_mutex);
}

void drv_us673_arm_book_followup(void)
{
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    s_g.cloud.followup_mic = true;
    xSemaphoreGive(s_g.play_mutex);
}

void drv_us673_clear_book_followup(void)
{
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    s_g.cloud.followup_mic = false;
    xSemaphoreGive(s_g.play_mutex);
}

bool drv_us673_is_book(void)
{
    return s_g.cloud.is_book;
}

bool drv_us673_book_owns_player(void)
{
    bool owns;
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    owns = s_g.cloud.is_book && s_g.play == PLAY_CLOUD &&
           s_g.round_gen == s_g.owner_gen;
    xSemaphoreGive(s_g.play_mutex);
    return owns;
}

void drv_us673_set_wake_enable(bool enable)
{
    s_g.wake_enable = enable;   /* update SoT before applying; single-byte store, read unlocked by RX task */
    uint8_t v = enable ? 1 : 0;
    cias_send(BYLE_CODEC_SET_WAKE_ENABLE, DEF_FILL, 1, &v);
}

bool drv_us673_get_wake_enable(void)
{
    return s_g.wake_enable;
}

esp_err_t drv_us673_ota_begin(void)
{
    if (!s_g.running || !s_g.play_mutex || !s_g.tx_mutex || !s_g.tx_queue) {
        return ESP_ERR_INVALID_STATE;
    }

    /* First acquire the physical transport. Until this block commits, no
       playback state is destroyed, so every failure can cleanly reopen CIAS. */
    xSemaphoreTake(s_g.tx_mutex, portMAX_DELAY);
    if (s_bridge_active || s_g.ota_running || s_g.factory_transition) {
        xSemaphoreGive(s_g.tx_mutex);
        return ESP_ERR_INVALID_STATE;
    }
    s_g.ota_running = true;
    xQueueReset(s_g.tx_queue);
    esp_err_t err = uart_wait_tx_done(CIAS_UART_NUM, pdMS_TO_TICKS(100));
    if (err != ESP_OK) {
        s_g.ota_running = false;
        xSemaphoreGive(s_g.tx_mutex);
        joyinside_log_err(TAG, "OTA begin: UART did not quiesce: %s", esp_err_to_name(err));
        return err;
    }
    bool mic_queued = cias_queue_mic_stop(true);
    bool stop_queued = cias_send_ex(BYLE_CODEC_INTERRUPT_TTS_PLAY, DEF_FILL, 0, NULL, true);
    if (!mic_queued || !stop_queued) {
        xQueueReset(s_g.tx_queue);
        s_g.ota_running = false;
        xSemaphoreGive(s_g.tx_mutex);
        joyinside_log_err(TAG, "OTA begin: failed to queue quiesce controls");
        return ESP_FAIL;
    }

    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    bool waiting_prompt = play_is_prompt(s_g.play);
    s_g.owner_gen++;
    s_g.play = PLAY_IDLE;
    s_g.play_started = false;
    s_g.prompt.len = 0;
    s_g.prompt.read = 0;
    s_g.factory_tone = FACTORY_TONE_OFF;
    play_ring_reset();
    drain_wdt_disarm();
    prebuf_timer_disarm_locked();
    s_g.cloud.tts_done = false;
    s_g.cloud.book_eof = false;
    s_g.cloud.end_sent = false;
    s_g.cloud.parked_get = false;
    s_g.cloud.hd_block = false;
    s_g.cloud.underrun = false;
    s_g.cloud.is_book = false;
    s_g.cloud.prebuffering = false;
    s_g.cloud.prebuf_since = 0;
    s_g.cloud.followup_mic = false;
    s_g.cloud.book_lead_pending = false;
    s_g.cloud.book_skip = 0;
    book_lead_len = 0;
    xSemaphoreGive(s_g.play_mutex);
    xSemaphoreGive(s_g.tx_mutex);

    if (s_g.prompt_queue) {
        prompt_cancel_queued();
    }
    if (waiting_prompt) {
        xSemaphoreGive(s_g.prompt_done_sem);
    }
    xSemaphoreGive(s_g.prompt_get_sem);
    drv_us673_encode_reset();
    joyinside_log_info(TAG, "US673 CIAS channel reserved for OTA; stop controls queued");
    return ESP_OK;
}

void drv_us673_ota_abort(void)
{
    s_g.ota_running = false;
}

bool drv_us673_is_ota_running(void)
{
    return s_g.ota_running;
}

static bool cias_queue_mic_stop(bool ota_allowed)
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

bool drv_us673_mic_stop(void)
{
    return cias_queue_mic_stop(false);
}

void drv_us673_reset_owner(void)
{
    bool waiting_prompt;
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    waiting_prompt = play_is_prompt(s_g.play);
    s_g.owner_gen++;   /* barge-in: retire the round so its late play_reset no-ops */
    s_g.play = PLAY_IDLE;
    s_g.play_started = false;
    s_g.prompt.len = 0;
    s_g.prompt.read = 0;
    play_ring_reset();
    drain_wdt_disarm();
    prebuf_timer_disarm_locked();
    s_g.cloud.is_book = false;
    s_g.cloud.prebuffering = false;
    s_g.cloud.prebuf_since = 0;
    s_g.cloud.underrun = false;
    s_g.cloud.followup_mic = false;
    s_g.cloud.prompt_follow_feed = false;
    taskENTER_CRITICAL(&s_restart_mux);
    s_g.wake_pending = false;
    taskEXIT_CRITICAL(&s_restart_mux);
    xSemaphoreGive(s_g.play_mutex);
    if (waiting_prompt) {
        xSemaphoreGive(s_g.prompt_done_sem);
    }
    xSemaphoreGive(s_g.prompt_get_sem);
}

bool drv_us673_is_playing(void)
{
    return s_g.play != PLAY_IDLE || s_g.ring.used > 0;
}

int drv_us673_pending_bytes(void)
{
    int used;
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    used = s_g.ring.used;
    xSemaphoreGive(s_g.play_mutex);
    return used;
}

void drv_us673_uplink_block_begin(void)
{
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    s_g.cloud.hd_block = true;
    s_g.cloud.tts_done = false;
    s_g.cloud.book_eof = false;
    s_g.cloud.end_sent = false;
    s_g.cloud.parked_get = false;
    drain_wdt_disarm();
    xSemaphoreGive(s_g.play_mutex);
}

void drv_us673_reply_all_sent(void)
{
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    s_g.cloud.tts_done = true;
    play_serve_get_locked();
    cloud_try_release_uplink();
    xSemaphoreGive(s_g.play_mutex);
}

/* Audiobook counterpart of reply_all_sent: marks the chapter body fully queued.
   Kept separate so a dialog-round TTS_COMPLETE can never END a book stream. */
void drv_us673_book_all_sent(void)
{
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    s_g.cloud.book_eof = true;
    play_serve_get_locked();
    cloud_try_release_uplink();
    xSemaphoreGive(s_g.play_mutex);
}

/* One-shot restart report: true if US673 re-initialized mid-session since the
   last check (or since the book round started); consumes the record. */
bool drv_us673_wake_pending(void)
{
    taskENTER_CRITICAL(&s_restart_mux);
    bool pending = s_g.wake_pending;
    taskEXIT_CRITICAL(&s_restart_mux);
    return pending;
}

void drv_us673_wake_acknowledge(void)
{
    taskENTER_CRITICAL(&s_restart_mux);
    s_g.wake_pending = false;
    taskEXIT_CRITICAL(&s_restart_mux);
}

bool drv_us673_book_restart_pending(void)
{
    taskENTER_CRITICAL(&s_restart_mux);
    bool r = s_g.us673_restarted;
    s_g.us673_restarted = false;
    taskEXIT_CRITICAL(&s_restart_mux);
    return r;
}

bool drv_us673_book_drain_timed_out(void)
{
    bool timed_out;
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    timed_out = s_g.cloud.drain_timed_out;
    xSemaphoreGive(s_g.play_mutex);
    return timed_out;
}

void drv_us673_uplink_block_clear(void)
{
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    s_g.cloud.hd_block = false;
    s_g.cloud.tts_done = false;
    s_g.cloud.book_eof = false;
    s_g.cloud.end_sent = false;
    s_g.cloud.parked_get = false;
    s_g.cloud.followup_mic = false;
    s_g.cloud.prompt_follow_feed = false;
    drain_wdt_disarm();
    xSemaphoreGive(s_g.play_mutex);
}

int drv_us673_recv_encode(uint8_t *buf, int buf_len, int timeout_ms)
{
    encode_packet_t pkt;
    if (xQueueReceive(s_g.encode_queue, &pkt, pdMS_TO_TICKS(timeout_ms)) != pdPASS) {
        return 0;
    }
    int copy_len = pkt.len > buf_len ? buf_len : pkt.len;
    memcpy(buf, pkt.data, copy_len);
    return copy_len;
}

void drv_us673_encode_reset(void)
{
    if (!s_g.encode_queue) {
        return;
    }
    encode_packet_t pkt;
    while (xQueueReceive(s_g.encode_queue, &pkt, 0) == pdPASS) {
    }
}

/* ── prompt playback ─────────────────────────────────────────────────────── */

void drv_us673_set_prompt_callbacks(drv_us673_prompt_takeover_cb_t takeover,
                                    drv_us673_prompt_done_cb_t done,
                                    void *ctx)
{
    s_prompt_takeover_cb = takeover;
    s_prompt_done_cb = done;
    s_prompt_cb_ctx = ctx;
}

static bool prompt_takeover_join(prompt_request_t *req)
{
    xSemaphoreTake(s_g.prompt_arb_mutex, portMAX_DELAY);
    bool joined = s_g.prompt_takeover_active != 0;
    if (joined) {
        req->took_book = true;
        req->takeover_id = s_g.prompt_takeover_active;
        s_g.prompt_takeover_pending++;
    }
    xSemaphoreGive(s_g.prompt_arb_mutex);
    return joined;
}

static bool prompt_takeover_begin(prompt_request_t *req)
{
    xSemaphoreTake(s_g.prompt_arb_mutex, portMAX_DELAY);
    bool begun = s_g.prompt_takeover_active == 0;
    if (begun) {
        s_g.prompt_takeover_active = ++s_g.prompt_takeover_seq;
        req->took_book = true;
        req->takeover_id = s_g.prompt_takeover_active;
        s_g.prompt_takeover_pending = 1;
    }
    xSemaphoreGive(s_g.prompt_arb_mutex);
    return begun;
}

static void prompt_notify_done(const prompt_request_t *req,
                               drv_us673_prompt_done_reason_t reason)
{
    bool notify = false;
    bool idle = false;
    xSemaphoreTake(s_g.prompt_arb_mutex, portMAX_DELAY);
    if (req->took_book && req->takeover_id != 0 &&
        req->takeover_id == s_g.prompt_takeover_active) {
        if (s_g.prompt_takeover_pending > 0) {
            s_g.prompt_takeover_pending--;
        }
        if (s_g.prompt_takeover_pending == 0) {
            s_g.prompt_takeover_active = 0;
            notify = true;
        }
    }
    if (s_g.prompt_pending > 0) {
        s_g.prompt_pending--;
        idle = s_g.prompt_pending == 0;
    }
    xSemaphoreGive(s_g.prompt_arb_mutex);
    if (notify && s_prompt_done_cb) {
        s_prompt_done_cb(true, reason, s_prompt_cb_ctx);
    }
    if (idle) {
        xSemaphoreGive(s_g.prompt_idle_sem);
    }
}

static void prompt_cancel_queued(void)
{
    if (!s_g.prompt_queue) {
        return;
    }
    prompt_request_t req;
    while (xQueueReceive(s_g.prompt_queue, &req, 0) == pdPASS) {
        prompt_notify_done(&req, DRV_US673_PROMPT_DONE_CANCELED);
    }
}

/* Prompts live under /v (see flash_mount_init); callers pass a bare name. */
#define PROMPT_MOUNT_BASE "/v/"

static bool prompt_name_to_path(const char *name, char *out, int out_size)
{
    if (!name || name[0] == '\0' || strchr(name, '/')) {
        return false;
    }
    int n = snprintf(out, out_size, PROMPT_MOUNT_BASE "%s", name);
    return n > 0 && n < out_size;
}

bool drv_us673_play_prompt(const char *name)
{
    if (!s_g.running || !s_g.prompt_queue) {
        return false;
    }
    /* OTA in progress: drop the prompt so its frames can't interleave with
       the OTA data stream on UART2. */
    if (s_g.ota_running) {
        joyinside_log_warn(TAG, "OTA in progress, dropping prompt: %s", name ? name : "(null)");
        return false;
    }
    prompt_request_t req = {0};
    if (!prompt_name_to_path(name, req.path, sizeof(req.path))) {
        joyinside_log_warn(TAG, "Play prompt: bad name %s", name ? name : "(null)");
        return false;
    }

    bool joined = prompt_takeover_join(&req);
    bool book_owner = false;
    if (!joined) {
        xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
        book_owner = s_g.cloud.is_book && s_g.play == PLAY_CLOUD &&
                     s_g.round_gen == s_g.owner_gen;
        xSemaphoreGive(s_g.play_mutex);
    }

    if (book_owner && s_prompt_takeover_cb) {
        if (!s_prompt_takeover_cb(s_prompt_cb_ctx)) {
            joyinside_log_warn(TAG, "Audiobook takeover had no resumable context: %s", req.path);
        } else if (!prompt_takeover_begin(&req)) {
            (void)prompt_takeover_join(&req);
        }
    }

    /* Linearize enqueue with reset_owner: a wake after this point retires the
       queued request by advancing owner_gen. */
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    if (s_g.ota_running) {
        xSemaphoreGive(s_g.play_mutex);
        joyinside_log_warn(TAG, "OTA started while queuing prompt, dropped %s", req.path);
        prompt_notify_done(&req, DRV_US673_PROMPT_DONE_CANCELED);
        return false;
    }
    req.owner_gen = s_g.owner_gen;
    xSemaphoreTake(s_g.prompt_arb_mutex, portMAX_DELAY);
    bool was_idle = s_g.prompt_pending == 0;
    s_g.prompt_pending++;
    if (was_idle) {
        xSemaphoreTake(s_g.prompt_idle_sem, 0);
    }
    xSemaphoreGive(s_g.prompt_arb_mutex);
    BaseType_t queued = xQueueSend(s_g.prompt_queue, &req, 0);
    xSemaphoreGive(s_g.play_mutex);
    if (queued != pdPASS) {
        joyinside_log_warn(TAG, "Play prompt: queue full, dropped %s", req.path);
        prompt_notify_done(&req, DRV_US673_PROMPT_DONE_CANCELED);
        return false;
    }
    return true;
}

bool drv_us673_wait_prompts_idle(uint32_t timeout_ms)
{
    if (!s_g.running || !s_g.prompt_arb_mutex || !s_g.prompt_idle_sem) {
        return false;
    }

    TickType_t started = xTaskGetTickCount();
    TickType_t timeout = pdMS_TO_TICKS(timeout_ms);
    for (;;) {
        xSemaphoreTake(s_g.prompt_arb_mutex, portMAX_DELAY);
        bool idle = s_g.prompt_pending == 0;
        xSemaphoreGive(s_g.prompt_arb_mutex);
        if (idle) {
            return true;
        }

        TickType_t elapsed = xTaskGetTickCount() - started;
        if (elapsed >= timeout ||
            xSemaphoreTake(s_g.prompt_idle_sem, timeout - elapsed) != pdTRUE) {
            return false;
        }
    }
}

static int prompt_load_file(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        joyinside_log_warn(TAG, "Prompt file not found: %s", path);
        return -1;
    }
    int flen = fread(s_g.prompt.buf, 1, PROMPT_BUF_SIZE, fp);
    fclose(fp);
    if (flen <= 0) {
        return -1;
    }
    if (flen >= PROMPT_BUF_SIZE) {
        joyinside_log_warn(TAG, "Prompt %s >= %d bytes, truncated", path, PROMPT_BUF_SIZE);
    }

    int fs = 0;
    while (fs < flen - 1 && !(s_g.prompt.buf[fs] == 0xFF && (s_g.prompt.buf[fs + 1] & 0xE0) == 0xE0)) {
        fs++;
    }
    int frlen = (fs <= flen - 4) ? mp3_frame_len(s_g.prompt.buf + fs) : 0;
    if (frlen <= 0) {
        return flen;
    }
    int sil = frlen * PROMPT_SILENCE_FRAMES;
    if (flen + sil > PROMPT_BUF_SIZE) {
        return flen;
    }
    uint8_t hdr[4];
    memcpy(hdr, s_g.prompt.buf + fs, 4);
    memmove(s_g.prompt.buf + fs + sil, s_g.prompt.buf + fs, flen - fs);
    for (int i = 0; i < PROMPT_SILENCE_FRAMES; i++) {
        uint8_t *f = s_g.prompt.buf + fs + i * frlen;
        memcpy(f, hdr, 4);
        memset(f + 4, 0, frlen - 4);
    }
    return flen + sil;
}

static void cias_prompt_task(void *arg)
{
    (void)arg;
    prompt_request_t req;
    while (s_g.running) {
        if (xQueueReceive(s_g.prompt_queue, &req, portMAX_DELAY) != pdPASS) {
            continue;
        }
        xSemaphoreTake(s_g.prompt_done_sem, 0);
        xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
        bool stale = req.owner_gen != s_g.owner_gen;
        xSemaphoreGive(s_g.play_mutex);
        if (stale) {
            joyinside_log_info(TAG, "Prompt canceled before start: %s", req.path);
            prompt_notify_done(&req, DRV_US673_PROMPT_DONE_CANCELED);
            continue;
        }

        int len = prompt_load_file(req.path);
        if (len <= 0) {
            prompt_notify_done(&req, DRV_US673_PROMPT_DONE_FAILED);
            continue;
        }
        joyinside_log_info(TAG, "Prompt play: %s (%d bytes)", req.path, len);

        xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
        if (req.owner_gen != s_g.owner_gen) {
            xSemaphoreGive(s_g.play_mutex);
            joyinside_log_info(TAG, "Prompt canceled while loading: %s", req.path);
            prompt_notify_done(&req, DRV_US673_PROMPT_DONE_CANCELED);
            continue;
        }
        if (s_g.play == PLAY_CLOUD) {
            play_ring_reset();
            s_g.play_started = false;
        }
        s_g.play = PLAY_PROMPT_STOP;
        s_g.prompt.len = len;
        s_g.prompt.read = 0;
        xSemaphoreGive(s_g.play_mutex);

        xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
        bool current = req.owner_gen == s_g.owner_gen && s_g.play == PLAY_PROMPT_STOP;
        xSemaphoreGive(s_g.play_mutex);
        if (!current) {
            joyinside_log_info(TAG, "Prompt canceled while stopping: %s", req.path);
            prompt_notify_done(&req, DRV_US673_PROMPT_DONE_CANCELED);
            continue;
        }

        xSemaphoreTake(s_g.prompt_stop_sem, 0);
        if (!cias_send_owner_control(BYLE_CODEC_INTERRUPT_TTS_PLAY, req.owner_gen)) {
            joyinside_log_warn(TAG, "Prompt stop control queue full: %s", req.path);
        }
        if (xSemaphoreTake(s_g.prompt_stop_sem,
                           pdMS_TO_TICKS(PROMPT_STOP_WAIT_MS)) != pdTRUE) {
            play_ack_timeout_bump("prompt stop confirm timeout");
            xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
            if (req.owner_gen == s_g.owner_gen && s_g.play == PLAY_PROMPT_STOP) {
                s_g.play = PLAY_IDLE;
                s_g.play_started = false;
                s_g.prompt.len = 0;
                s_g.prompt.read = 0;
                s_g.cloud.parked_get = false;
            }
            xSemaphoreGive(s_g.play_mutex);
            prompt_notify_done(&req, DRV_US673_PROMPT_DONE_FAILED);
            continue;
        }
        xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
        current = req.owner_gen == s_g.owner_gen && s_g.play == PLAY_PROMPT_STOP;
        xSemaphoreGive(s_g.play_mutex);
        if (!current) {
            joyinside_log_info(TAG, "Prompt canceled after stop confirm: %s", req.path);
            prompt_notify_done(&req, DRV_US673_PROMPT_DONE_CANCELED);
            continue;
        }

        bool started = false;
        bool canceled = false;
        for (int attempt = 0; attempt < PROMPT_START_RETRY; attempt++) {
            bool served_parked = false;
            bool start_queued = false;
            xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
            xSemaphoreTake(s_g.prompt_get_sem, 0);
            current = req.owner_gen == s_g.owner_gen &&
                      (s_g.play == PLAY_PROMPT_STOP || s_g.play == PLAY_PROMPT_FEED);
            if (current) {
                start_queued = cias_send_ex(BYLE_CODEC_NET_PLAY_START_CODEC,
                                             DEF_FILL, 0, NULL, false);
                /* A GET can land in IDLE between the old stream's END and this
                   prompt takeover; only count it when START and its response
                   were both actually queued. */
                if (start_queued) {
                    s_g.play = PLAY_PROMPT_FEED;
                    served_parked = play_serve_get_locked();
                }
            }
            xSemaphoreGive(s_g.play_mutex);
            if (!current) {
                canceled = true;
                break;
            }
            if (!start_queued) {
                vTaskDelay(pdMS_TO_TICKS(50));
                continue;
            }
            if (served_parked) {
                started = true;
                break;
            }

            if (xSemaphoreTake(s_g.prompt_get_sem, pdMS_TO_TICKS(PROMPT_START_GET_WAIT_MS)) == pdTRUE) {
                xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
                current = req.owner_gen == s_g.owner_gen && s_g.play == PLAY_PROMPT_FEED;
                bool served = current && (!s_g.cloud.parked_get || play_serve_get_locked());
                xSemaphoreGive(s_g.play_mutex);
                if (!current) {
                    canceled = true;
                    break;
                }
                if (served) {
                    started = true;
                    break;
                }
                joyinside_log_warn(TAG, "Prompt GET response queue full, retrying START");
                continue;
            }

            xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
            current = req.owner_gen == s_g.owner_gen &&
                      (s_g.play == PLAY_PROMPT_STOP || s_g.play == PLAY_PROMPT_FEED);
            xSemaphoreGive(s_g.play_mutex);
            if (!current) {
                canceled = true;
                break;
            }
            joyinside_log_warn(TAG, "Prompt START got no GET, resending START (attempt %d)", attempt + 1);
        }
        if (canceled) {
            joyinside_log_info(TAG, "Prompt canceled while starting: %s", req.path);
            xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
            if (req.owner_gen == s_g.owner_gen &&
                (s_g.play == PLAY_PROMPT_STOP || s_g.play == PLAY_PROMPT_FEED)) {
                s_g.play = PLAY_IDLE;
                s_g.play_started = false;
                s_g.prompt.len = 0;
                s_g.prompt.read = 0;
                s_g.cloud.parked_get = false;
                play_ring_reset();
            }
            xSemaphoreGive(s_g.play_mutex);
            prompt_notify_done(&req, DRV_US673_PROMPT_DONE_CANCELED);
            continue;
        }
        if (!started) {
            joyinside_log_warn(TAG, "Prompt START never got GET, US673 declined; back to IDLE");
            xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
            if (req.owner_gen == s_g.owner_gen &&
                (s_g.play == PLAY_PROMPT_STOP || s_g.play == PLAY_PROMPT_FEED)) {
                s_g.play = PLAY_IDLE;
                s_g.play_started = false;
                s_g.prompt.len = 0;
                s_g.prompt.read = 0;
                play_ring_reset();
            }
            xSemaphoreGive(s_g.play_mutex);
            prompt_notify_done(&req, DRV_US673_PROMPT_DONE_FAILED);
            continue;
        }
        if (xSemaphoreTake(s_g.prompt_done_sem,
                           pdMS_TO_TICKS(PROMPT_DRAIN_WAIT_MS)) == pdTRUE) {
            xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
            bool completed = req.owner_gen == s_g.owner_gen &&
                             !play_is_prompt(s_g.play);
            xSemaphoreGive(s_g.play_mutex);
            prompt_notify_done(&req, completed ? DRV_US673_PROMPT_DONE_PLAYED
                                                : DRV_US673_PROMPT_DONE_CANCELED);
        } else {
            play_ack_timeout_bump("prompt play-done timeout");
            xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
            bool canceled = req.owner_gen != s_g.owner_gen;
            if (!canceled && play_is_prompt(s_g.play)) {
                s_g.play = PLAY_IDLE;
                s_g.play_started = false;
                s_g.prompt.len = 0;
                s_g.prompt.read = 0;
                s_g.cloud.parked_get = false;
            }
            xSemaphoreGive(s_g.play_mutex);
            prompt_notify_done(&req, canceled ? DRV_US673_PROMPT_DONE_CANCELED
                                              : DRV_US673_PROMPT_DONE_FAILED);
        }
    }
    vTaskDelete(NULL);
}

/* ── command handling ────────────────────────────────────────────────────── */

static void play_on_data_get(void)
{
    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    s_g.cloud.parked_get = true;
    xSemaphoreGive(s_g.prompt_get_sem);
    /* Factory modes serve GETs in PLAY_IDLE on the spot; warn only when there
       is genuinely no producer behind the channel. */
    if (s_g.play == PLAY_IDLE && !s_g.factory_tone) {
        joyinside_log_warn(TAG, "RX GET landed in IDLE (parked, not dropped)");
    }
    play_serve_get_locked();
    xSemaphoreGive(s_g.play_mutex);
}

static void play_on_tts_end(void)
{
    bool stop_confirmed = false;
    bool prompt_done = false;
    bool start_cloud = false;
    bool cloud_done = false;
    bool open_followup_mic = false;

    xSemaphoreTake(s_g.play_mutex, portMAX_DELAY);
    s_g.hang.no_ack = 0;
    s_g.hang.reported = false;
    drain_wdt_disarm();

    switch (s_g.play) {
        case PLAY_PROMPT_STOP:
            stop_confirmed = true;
            break;
        case PLAY_PROMPT_DRAIN:
            s_g.prompt.len = 0;
            s_g.prompt.read = 0;
            if (s_g.cloud.prebuffering) {
                s_g.cloud.prebuf_since = 0;
            }
            prompt_done = true;
            if (s_g.ring.used > 0 && s_g.cloud.prompt_follow_feed) {
                s_g.play = PLAY_CLOUD;
                s_g.play_started = true;
                start_cloud = true;
            } else {
                play_ring_reset();   /* 无云 TTS 生产者:清残留,防空流(0x0201→0x020C 空转) */
                s_g.play = PLAY_IDLE;
                s_g.play_started = false;
                cloud_try_release_uplink();
            }
            s_g.cloud.prompt_follow_feed = false;
            break;
        case PLAY_PROMPT_FEED:
            break;
        case PLAY_CLOUD:
        case PLAY_IDLE:
        default:
            if (s_g.play == PLAY_CLOUD) {
                cloud_done = true;
            }
            s_g.play_started = false;
            play_ring_reset();
            s_g.play = PLAY_IDLE;
            s_g.cloud.tts_done = false;
            s_g.cloud.book_eof = false;
            s_g.cloud.end_sent = false;
            s_g.cloud.parked_get = false;
            s_g.cloud.hd_block = false;
            if (cloud_done && s_g.cloud.followup_mic && !s_g.cloud.is_book) {
                s_g.cloud.followup_mic = false;
                open_followup_mic = true;
            }
            break;
    }
    xSemaphoreGive(s_g.play_mutex);

    if (stop_confirmed) {
        xSemaphoreGive(s_g.prompt_stop_sem);
    }
    if (prompt_done) {
        xSemaphoreGive(s_g.prompt_done_sem);
    }
    if (start_cloud) {
        cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
    }
    if (open_followup_mic) {
        cias_send(BYLE_CODEC_SET_ENTER_WAKE_UP, DEF_FILL, 0, NULL);
        joyinside_log_info(TAG, "Post-book follow-up: mic opened without wake word");
    }
    if (cloud_done && s_cb.on_reply_finished) {
        s_cb.on_reply_finished(s_cb.ctx);
    }
}

static void drain_wdt_cb(void *arg)
{
    (void)arg;
    bool recovered = false;
    if (xSemaphoreTake(s_g.play_mutex, pdMS_TO_TICKS(200)) != pdTRUE) {
        if (s_g.drain_wdt) {
            if (esp_timer_start_once(s_g.drain_wdt, 2 * 1000 * 1000) != ESP_OK) {
                joyinside_log_warn(TAG, "drain_wdt re-arm failed (watchdog off!)");
            }
        }
        return;
    }
    if (s_g.play == PLAY_CLOUD && s_g.cloud.end_sent) {
        s_g.cloud.drain_timed_out = s_g.cloud.is_book;
        play_ring_reset();
        s_g.play = PLAY_IDLE;
        s_g.play_started = false;
        s_g.cloud.tts_done = false;
        s_g.cloud.book_eof = false;
        s_g.cloud.end_sent = false;
        s_g.cloud.parked_get = false;
        s_g.cloud.hd_block = false;
        s_g.hang.no_ack = 0;
        s_g.hang.reported = false;
        recovered = true;
    }
    xSemaphoreGive(s_g.play_mutex);
    if (recovered) {
        joyinside_log_err(TAG, "Drain timeout: no 0x020d after END for %ds, forcing round reset",
                 CLOUD_DRAIN_WDT_US / 1000000);
        if (s_cb.on_reply_finished) {
            s_cb.on_reply_finished(s_cb.ctx);
        }
    }
}

bool drv_us673_get_last_wake_rms(float *rms)
{
    if (!rms || !s_g.wake_rms_valid) {
        return false;
    }
    *rms = s_g.wake_rms;
    return true;
}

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
            taskENTER_CRITICAL(&s_restart_mux);
            s_g.wake_pending = true;
            taskEXIT_CRITICAL(&s_restart_mux);
            if (s_cb.on_wake) {
                s_cb.on_wake(s_cb.ctx);
            }
            break;
        case BYLE_CODEC_VAD_START:
            drv_us673_encode_reset();
            break;
        case BYLE_CODEC_PCM_MIDDLE: {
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
            if (s_cb.on_offline_asr_timeout) {
                s_cb.on_offline_asr_timeout(s_cb.ctx);
            }
            break;
        case BYLE_CODEC_CIAS_SEND_KEY_WORD:
            if (s_cb.on_offline_keyword && data && len > 0) {
                joyinside_log_info(TAG, "Offline keyword: %.*s", (int)len, (const char *)data);
                s_cb.on_offline_keyword(data, len, s_cb.ctx);
            }
            break;
        case BYLE_CODEC_PLAY_DATA_GET:
            if (!s_g.ota_running) {
                play_on_data_get();
            }
            break;
        case BYLE_CODEC_PLAY_TTS_END:
            play_on_tts_end();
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
            taskENTER_CRITICAL(&s_restart_mux);
            if (s_g.version_query_pending) {
                s_g.version_query_pending = false;   /* boot handshake: expected */
            } else {
                s_g.us673_restarted = true;
                restarted = true;
            }
            taskEXIT_CRITICAL(&s_restart_mux);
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

static void cias_rx_task(void *arg)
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

/* ── init / deinit ───────────────────────────────────────────────────────── */

static void cias_free_resources(void)
{
    if (s_g.drain_wdt)       { esp_timer_stop(s_g.drain_wdt); esp_timer_delete(s_g.drain_wdt); s_g.drain_wdt = NULL; }
    if (s_g.prebuf_timer)    { esp_timer_stop(s_g.prebuf_timer); esp_timer_delete(s_g.prebuf_timer); s_g.prebuf_timer = NULL; }
    if (s_g.prompt_done_sem) { vSemaphoreDelete(s_g.prompt_done_sem); s_g.prompt_done_sem = NULL; }
    if (s_g.prompt_stop_sem) { vSemaphoreDelete(s_g.prompt_stop_sem); s_g.prompt_stop_sem = NULL; }
    if (s_g.prompt_get_sem)  { vSemaphoreDelete(s_g.prompt_get_sem);  s_g.prompt_get_sem = NULL; }
    if (s_g.prompt_idle_sem) { vSemaphoreDelete(s_g.prompt_idle_sem); s_g.prompt_idle_sem = NULL; }
    if (s_g.prompt_queue)    { vQueueDelete(s_g.prompt_queue); s_g.prompt_queue = NULL; }
    if (s_g.prompt_arb_mutex) { vSemaphoreDelete(s_g.prompt_arb_mutex); s_g.prompt_arb_mutex = NULL; }
    if (s_g.prompt.buf)      { app_mem_free(s_g.prompt.buf); s_g.prompt.buf = NULL; }
    if (s_g.play_mutex)      { vSemaphoreDelete(s_g.play_mutex); s_g.play_mutex = NULL; }
    if (s_g.tx_mutex)        { vSemaphoreDelete(s_g.tx_mutex); s_g.tx_mutex = NULL; }
    if (s_g.send_scratch)    { app_mem_free(s_g.send_scratch); s_g.send_scratch = NULL; }
    if (s_g.audio_ready_sem) { vSemaphoreDelete(s_g.audio_ready_sem); s_g.audio_ready_sem = NULL; }
    if (s_g.tx_queue)        { vQueueDeleteWithCaps(s_g.tx_queue); s_g.tx_queue = NULL; }
    if (s_g.ring.buf)        { app_mem_free(s_g.ring.buf); s_g.ring.buf = NULL; }
    if (s_g.encode_queue)    { vQueueDeleteWithCaps(s_g.encode_queue); s_g.encode_queue = NULL; }
    uart_driver_delete(CIAS_UART_NUM);
}

esp_err_t drv_us673_init(const drv_us673_config_t *config)
{
    if (s_g.running) {
        joyinside_log_err(TAG, "Init failed: already initialised");
        return ESP_ERR_INVALID_STATE;
    }
    memset(&s_g, 0, sizeof(s_g));
    memset(&s_cb, 0, sizeof(s_cb));
    if (config) {
        s_cb = *config;
    }
    /* Seed wake-enable SoT from the config callback; set_wake_enable is the
       sole mutator from here on. */
    s_g.wake_enable = cb_audio_enabled();
    /* Seed dialogue-mode SoT from the config callback (build-time default);
       drv_us673_set_multi_dialogue is the sole runtime mutator. */
    s_g.multi_dialogue = cb_multi_dialogue();

    uart_config_t cfg = {
        .baud_rate = CIAS_UART_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    if (uart_param_config(CIAS_UART_NUM, &cfg) != ESP_OK ||
        uart_set_pin(CIAS_UART_NUM, CIAS_UART_TX_PIN, CIAS_UART_RX_PIN, -1, -1) != ESP_OK ||
        uart_driver_install(CIAS_UART_NUM, CIAS_UART_BUF_SIZE * 2, CIAS_UART_BUF_SIZE, 0, NULL, 0) != ESP_OK) {
        joyinside_log_err(TAG, "Init failed: UART2 driver install/config error");
        cias_free_resources();
        return ESP_FAIL;
    }

    s_g.encode_queue = xQueueCreateWithCaps(ENCODE_DATA_QUEUE_LEN, sizeof(encode_packet_t), MALLOC_CAP_SPIRAM);
    s_g.tx_queue = xQueueCreateWithCaps(CIAS_TX_QUEUE_LEN, sizeof(cias_tx_frame_t), MALLOC_CAP_SPIRAM);
    s_g.ring.buf = app_mem_alloc_psram(PLAY_RING_BUF_SIZE);
    s_g.send_scratch = app_mem_alloc_psram(CIAS_MAX_DATA_LEN);
    s_g.prompt.buf = app_mem_alloc_psram(PROMPT_BUF_SIZE);
    s_g.audio_ready_sem = xSemaphoreCreateBinary();
    s_g.play_mutex = xSemaphoreCreateMutex();
    s_g.tx_mutex = xSemaphoreCreateMutex();
    s_g.prompt_queue = xQueueCreate(PROMPT_QUEUE_LEN, sizeof(prompt_request_t));
    s_g.prompt_arb_mutex = xSemaphoreCreateMutex();
    s_g.prompt_stop_sem = xSemaphoreCreateBinary();
    s_g.prompt_done_sem = xSemaphoreCreateBinary();
    s_g.prompt_get_sem = xSemaphoreCreateBinary();
    s_g.prompt_idle_sem = xSemaphoreCreateBinary();
    if (!s_g.encode_queue || !s_g.tx_queue || !s_g.ring.buf || !s_g.send_scratch ||
        !s_g.prompt.buf || !s_g.audio_ready_sem || !s_g.play_mutex || !s_g.tx_mutex ||
        !s_g.prompt_queue || !s_g.prompt_arb_mutex || !s_g.prompt_stop_sem ||
        !s_g.prompt_done_sem || !s_g.prompt_get_sem || !s_g.prompt_idle_sem) {
        joyinside_log_err(TAG, "Init failed: out of memory for buffers/queues");
        cias_free_resources();
        return ESP_ERR_NO_MEM;
    }
    app_mem_pool_register("us673_play_ring", s_g.ring.buf, PLAY_RING_BUF_SIZE);
    app_mem_pool_register("us673_prompt_buf", s_g.prompt.buf, PROMPT_BUF_SIZE);

    esp_timer_create_args_t drain_wdt_args = { .callback = drain_wdt_cb, .name = "us673_drain_wdt" };
    esp_timer_create_args_t prebuf_timer_args = { .callback = prebuf_timer_cb, .name = "us673_prebuf" };
    if (esp_timer_create(&drain_wdt_args, &s_g.drain_wdt) != ESP_OK ||
        esp_timer_create(&prebuf_timer_args, &s_g.prebuf_timer) != ESP_OK) {
        joyinside_log_err(TAG, "Init failed: could not create playback timers");
        cias_free_resources();
        return ESP_FAIL;
    }

    s_g.running = true;

    app_task_spec_t rx_spec = {
        .name = "cias_rx", .fn = cias_rx_task, .stack_bytes = APP_TASK_STACK_CIAS_RX,
        .priority = APP_TASK_PRIO_CIAS_RX, .core_id = APP_TASK_CORE_CIAS, .caps = 0,
    };
    app_task_spec_t prompt_spec = {
        .name = "cias_prompt", .fn = cias_prompt_task, .stack_bytes = APP_TASK_STACK_CIAS_PROMPT,
        .priority = APP_TASK_PRIO_CIAS_PROMPT, .core_id = APP_TASK_CORE_ANY, .caps = MALLOC_CAP_SPIRAM,   /* PSRAM stack */
    };
    app_task_spec_t tx_spec = {
        .name = "cias_tx", .fn = cias_tx_task, .stack_bytes = APP_TASK_STACK_CIAS_TX,
        .priority = APP_TASK_PRIO_CIAS_TX, .core_id = APP_TASK_CORE_CIAS, .caps = 0,
    };
    if (app_task_create(&rx_spec, NULL, &s_g.rx_task) != ESP_OK ||
        app_task_create(&prompt_spec, NULL, &s_g.prompt_task) != ESP_OK ||
        app_task_create(&tx_spec, NULL, &s_g.tx_task) != ESP_OK) {
        joyinside_log_err(TAG, "Init failed: could not create CIAS tasks");
        s_g.running = false;
        cias_free_resources();
        return ESP_ERR_NO_MEM;
    }

    joyinside_log_info(TAG, "Init 'drv_us673': UART2 1Mbps up");

    /* Power-cycle US673 to cold-boot in lockstep, then push codec config. */
    drv_us673_power_off();
    vTaskDelay(pdMS_TO_TICKS(100));   /* ensure US673 fully powered down */
    drv_us673_power_on();
    cias_config_after_ready();
    return ESP_OK;
}

void drv_us673_deinit(void)
{
    if (!s_g.running) {
        return;
    }
    drv_us673_set_prompt_callbacks(NULL, NULL, NULL);
    s_g.running = false;
    vTaskDelay(pdMS_TO_TICKS(80));   /* > tx_task 50 ms rx timeout: let it observe !running and self-delete */
    if (s_g.rx_task)     { vTaskDelete(s_g.rx_task); s_g.rx_task = NULL; }
    if (s_g.prompt_task) { vTaskDelete(s_g.prompt_task); s_g.prompt_task = NULL; }
    s_g.tx_task = NULL;
    cias_free_resources();
}
