/*
 * drv_us673.h — US673 voice co-processor driver (CIAS protocol over UART2, 1 Mbps).
 *
 * Owns frame TX/RX, US673 power, the single downstream player channel, the
 * upstream opus queue, and wake reporting (no cloud/session deps).
 *
 * ARBITRATION CONTRACT: exactly ONE player; prompt preempts; cloud/book feed a
 * 2 MB PSRAM ring US673 pulls via GET; abort/finish re-checks ownership first.
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "driver/uart.h"
#include "driver/gpio.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Owner-supplied callbacks (dependency inversion); optional, run on the
 *         driver's RX/player context — MUST be short and non-blocking
 */
typedef struct {
    void (*on_wake)(void *ctx);                              /*!< US673 reported a wake word */
    void (*on_offline_keyword)(const uint8_t *data, uint16_t len, void *ctx); /*!< Local ASR text (0x0309) */
    void (*on_offline_asr_timeout)(void *ctx);                /*!< Local ASR window ended (0x0120) */
    void (*on_uplink_ready)(void *ctx);                      /*!< One opus packet was queued for uplink */
    void (*on_reply_finished)(void *ctx);                    /*!< A cloud reply finished playing (0x020d) */
    void (*on_restarted)(void *ctx);                          /*!< US673 unexpectedly re-initialized (unsolicited 0x050C) */
    bool (*audio_enabled)(void *ctx);                        /*!< Mic/wake enabled? Default (NULL): true */
    bool (*chat_active)(void *ctx);                          /*!< In a dialog session? Default (NULL): false */
    bool (*multi_dialogue)(void *ctx);                       /*!< Full-duplex dialog? Default (NULL): true */
    void  *ctx;                                              /*!< Passed to every callback */
} drv_us673_config_t;

/**
 * @brief  Initialise the US673 link: UART2, tasks, buffers, power-up
 *
 * @note   Allocates the 2 MB play ring and 32 KB prompt buffer in PSRAM;
 *         blocks briefly probing US673 readiness (bounded ~5 s).
 *
 * @return  ESP_OK, ESP_ERR_INVALID_STATE, ESP_ERR_NO_MEM, or ESP_FAIL
 */
esp_err_t drv_us673_init(const drv_us673_config_t *config);

/**
 * @brief  Tear down the link and free all resources
 */
void drv_us673_deinit(void);

/* ── Prompt playback (highest-priority producer) ─────────────────────────── */

typedef enum {
    DRV_US673_PROMPT_DONE_PLAYED = 0,  /*!< 提示音播放完成 */
    DRV_US673_PROMPT_DONE_FAILED,      /*!< 提示音播放失败 */
    DRV_US673_PROMPT_DONE_CANCELED,    /*!< 提示音播放已取消 */
} drv_us673_prompt_done_reason_t;

typedef bool (*drv_us673_prompt_takeover_cb_t)(void *ctx);
typedef void (*drv_us673_prompt_done_cb_t)(bool took_book,
                                           drv_us673_prompt_done_reason_t reason,
                                           void *ctx);

/**
 * @brief  Register prompt/book arbitration callbacks
 *
 * @note   takeover runs on the caller that queues a prompt, before player state
 *         is changed; it returns true only when it paused a resumable audiobook.
 *         It must still retire the old player owner when no resume context can
 *         be created. done runs on the prompt task after the request reaches a
 *         terminal state. Both callbacks run without the driver play mutex held.
 */
void drv_us673_set_prompt_callbacks(drv_us673_prompt_takeover_cb_t takeover,
                                    drv_us673_prompt_done_cb_t done,
                                    void *ctx);

/**
 * @brief  Queue a local prompt for playback (preempts current playback)
 *
 * @note   Async: enqueues the path only, no file IO on the caller. The name is
 *         a bare file under the voice mount, e.g. "hello.mp3" -> /v/hello.mp3.
 *         If an audiobook owns the channel, the registered takeover callback
 *         pauses it before the request is queued.
 *
 * @return  true if enqueued; false if not initialised, bad name, or queue full
 */
bool drv_us673_play_prompt(const char *name);

/**
 * @brief  Wait until every prompt accepted before this call reaches a terminal state
 *
 * @note   Uses prompt terminal-state signalling, not a playback timing delay.
 *         A concurrently queued later prompt may extend the wait.
 *
 * @return true when no prompt remains; false on timeout or when not initialised
 */
bool drv_us673_wait_prompts_idle(uint32_t timeout_ms);

/* ── Streaming producers (cloud TTS / audiobook) ─────────────────────────── */

/* Max payload accepted by a single drv_us673_play_feed() call (== CIAS wire data
   cap). Producers MUST split larger buffers; over-length feeds are dropped.
   Single source of truth for svc_ai_cloud's BINARY-frame chunking. */
#define DRV_US673_FEED_MAX_LEN  1024

/* 下游播放环形缓冲区容量，以及服务层和驱动层共用的安全高水位。 */
#define DRV_US673_PLAY_RING_BYTES             (2 * 1024 * 1024)
#define DRV_US673_PLAY_RING_HIGH_WATER_BYTES  (DRV_US673_PLAY_RING_BYTES - 128 * 1024)

/* 无法根据文件大小和时长计算时，使用约 10 秒的 128kbps MP3 作为回退水位。 */
#define DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES  (160 * 1024)

void drv_us673_play_feed(const uint8_t *data, int len);       /*!< Feed cloud TTS mp3 to the ring (chunks ≤ DRV_US673_FEED_MAX_LEN) */
void drv_us673_play_feed_book(const uint8_t *data, int len);  /*!< Feed audiobook mp3 (dropped if not in book mode) */
void drv_us673_play_end(void);                                /*!< Signal end of the current stream */
void drv_us673_play_reset(void);                              /*!< Clear the downstream ring buffer */
bool drv_us673_book_recover(void);                            /*!< Self-heal: restart US673 play engine for an active book round (ai_book no-drain watchdog) */
bool drv_us673_book_force_end(void);                          /*!< Atomically reset/end only if the current book round still owns the player */
void drv_us673_book_all_sent(void);                           /*!< Audiobook EOF: chapter body fully queued (book-mode counterpart of reply_all_sent) */
bool drv_us673_book_restart_pending(void);                    /*!< One-shot: true if US673 re-initialized mid-session (unsolicited 0x050C) */
bool drv_us673_wake_pending(void);                            /*!< Non-consuming: wake RX arrived but deferred owner reset has not completed */
void drv_us673_wake_acknowledge(void);                        /*!< Clear wake latch when arbitration/event handling intentionally declines ownership reset */
bool drv_us673_book_drain_timed_out(void);                    /*!< True if the current book drain was forced idle by watchdog */
void drv_us673_reset_owner(void);                             /*!< Wake/barge-in: reset player ownership to IDLE */
bool drv_us673_is_playing(void);                              /*!< True while US673 still has audio to play */
int  drv_us673_pending_bytes(void);                           /*!< Bytes buffered but not yet pulled (backpressure) */
void drv_us673_set_book(bool is_book);                        /*!< Mark this playback round as audiobook */
void drv_us673_set_book_prebuffer_bytes(int bytes);           /*!< Set ESP-side playable-byte gate before audiobook starts */
bool drv_us673_is_book(void);                                 /*!< True if the current round is audiobook */
bool drv_us673_book_owns_player(void);                         /*!< True only while the active player owner is the current book round */
void drv_us673_arm_book_followup(void);                       /*!< Arm mic-open after the post-book reply finishes */
void drv_us673_clear_book_followup(void);                     /*!< Cancel the armed mic-open (book cycle takeover) */

/* ── Half-duplex uplink gate + reply-completion signalling ───────────────── */

void drv_us673_uplink_block_begin(void);   /*!< ASR final (single-turn): suppress uplink until reply plays out */
void drv_us673_reply_all_sent(void);       /*!< TTS complete: reply fully queued; finish once ring drains */
void drv_us673_uplink_block_clear(void);   /*!< Wake/exit: force-clear the uplink suppression */

/**
 * @brief  Push the current dialog-session state down to the driver
 *
 * @note   Driver-owned volatile bool read unlocked on the RX hot path to gate
 *         uplink PCM (drops upstream audio across an ESP32-only restart with a
 *         stale open mic); takes priority over the chat_active config callback.
 */
void drv_us673_set_chat_active(bool active);

/**
 * @brief  Whether the current dialog is full-duplex (multi-turn)
 *
 * @note   Reads the driver-owned SoT s_g.multi_dialogue (seeded from the config
 *         callback at init, mutated only via drv_us673_set_multi_dialogue()).
 *
 * @return  true for full-duplex/multi-turn, false for half-duplex single-turn
 */
bool drv_us673_is_multi_dialogue(void);

/**
 * @brief  Override the full-duplex/single-turn mode at runtime
 *
 * @note   Sole runtime mutator of the driver-owned SoT (seeded at init from the
 *         config callback); factory 0x0F08 toggles it on the line without a
 *         rebuild. Single-byte volatile store, no lock.
 */
void drv_us673_set_multi_dialogue(bool multi);

/* ── Upstream (record) opus ──────────────────────────────────────────────── */

/**
 * @brief  Read one queued opus packet from the US673 uplink (blocking w/ timeout)
 *
 * @param[out]  buf         Destination buffer
 * @param[in]   buf_len     Capacity of buf
 * @param[in]   timeout_ms  Max wait
 *
 * @return Bytes copied, or 0 on timeout
 */
int  drv_us673_recv_encode(uint8_t *buf, int buf_len, int timeout_ms);
void drv_us673_encode_reset(void);   /*!< Drain the uplink opus queue */

/* ── Control / power ─────────────────────────────────────────────────────── */

void drv_us673_set_volume(uint8_t volume_100);   /*!< 0..100 passthrough to US673 (>100 rejected) */
void drv_us673_set_mic_aec_gain(uint8_t mic_gain, uint8_t aec_gain);  /*!< MIC/AEC analog gain to US673 (0..19, level 4=0dB) */
void drv_us673_set_wake_enable(bool enable);      /*!< false suppresses KWS wake on US673 */
bool drv_us673_get_wake_enable(void);             /*!< current mic/wake-enable state (audio_enable SoT) */
void drv_us673_ota_resume(void);                   /*!< MCU OTA 结束后恢复唤醒开关 */
bool drv_us673_get_last_wake_rms(float *rms);     /*!< 0x0102 wake-energy RMS (normalized 0..1); false if US673 sent none */
esp_err_t drv_us673_ota_begin(void);               /*!< Exclusively quiesce CIAS audio and enter US673 OTA mode */
void drv_us673_ota_abort(void);                     /*!< OTA worker 未启动时解除通道占用 */
bool drv_us673_is_ota_running(void);               /*!< current OTA-in-progress state (rx path reads unlocked) */
bool drv_us673_mic_stop(void);                    /*!< Queue CIAS EXIT_WAKE_UP to stop recording at the source */
void drv_us673_power_on(void);                    /*!< IO9 low = on */
void drv_us673_power_off(void);                   /*!< IO9 high = off (latched through deep sleep) */

/* ── Factory audio test (production line) ────────────────────────────────────
 *
 * Drives the US673 speaker/mic for line testing; tone/loopback data is
 * generated on demand as US673 GETs pull it. Wake reporting is suppressed
 * while a factory mode is active.
 */

/**
 * @brief  Enter/leave a factory audio test mode
 *
 * @note   mode 0 (off) power-cycles the US673 and restores the normal MP3/OPUS
 *         codec config — it blocks ~1 s, so callers should answer any transport
 *         response first. Modes 1-3 return promptly.
 *
 * @param[in]  mode  0=off (restore normal), 1=1 kHz tone, 2=silence, 3=MIC->SPK loopback
 */
void drv_us673_factory_audio(int mode);

/* ── US673 firmware OTA frame bridge (dependency inversion) ──────────────────
 *
 * US673 upgrades ride the same CIAS/UART2 link (0x05xx). The OTA state machine
 * lives in iot_us673_ota; this driver only lends the raw frame channel
 * (send raw CIAS frames + route inbound 0x05xx to a registered handler), so
 * the driver stays free of esp_ota/partition/OTA-task dependencies.
 */

/**
 * @brief  Inbound-frame handler for the US673 OTA command range (0x05xx)
 *
 * @note   Runs on the driver's RX task — MUST be short and non-blocking.
 */
typedef void (*drv_us673_ota_frame_cb_t)(uint16_t cmd, const uint8_t *data, uint16_t len, void *ctx);

/**
 * @brief  Send a raw CIAS frame (used by the US673 OTA engine)
 *
 * @note   Enqueued to the shared TX queue (multi-producer safe, non-blocking);
 *         a full queue drops the frame — the OTA engine's retry self-heals.
 */
void drv_us673_cias_send_raw(uint16_t cmd, const uint8_t *data, uint16_t len);

/**
 * @brief  Register the handler for inbound 0x05xx OTA frames
 *
 * @param[in]  cb   Handler, or NULL to unregister
 * @param[in]  ctx  Passed back to cb
 */
void drv_us673_set_ota_frame_handler(drv_us673_ota_frame_cb_t cb, void *ctx);

/* ── US673 local-flash bridge (passthrough) ──────────────────────────────────
 *
 * Upgrades US673 firmware from a PC tool: ESP32 is a transparent byte pipe
 * between the PC (native USB via drv_at_uart) and US673 (UART2). While bridged,
 * ESP32 logging is silenced and CIAS frames suppressed (raw bytes only).
 * Auto-exits (esp_restart) after ~30 s of inactivity or on the 8-byte exit magic.
 */

/**
 * @brief  Raw byte sink toward the PC (native USB), registered by the owner
 *
 * @param[in]  data  Bytes read from US673 (UART2) to forward to the PC
 * @param[in]  len   Byte count
 */
typedef void (*drv_us673_host_sink_cb_t)(const uint8_t *data, int len);

void drv_us673_bridge_enter(void);                            /*!< Enter passthrough (silence logs, flush TX) */
bool drv_us673_bridge_active(void);                           /*!< True while bridged */
void drv_us673_bridge_forward(const uint8_t *data, int len);  /*!< Forward PC bytes to US673 (UART2); scans exit magic */
void drv_us673_set_bridge_host_sink(drv_us673_host_sink_cb_t cb);  /*!< Register the US673->PC sink */

/* ── 以下为驱动内部实现(CIAS 协议常量/播放引擎状态/内部函数),与公共 API 同头 ── */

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

#define PLAY_RING_BUF_SIZE      DRV_US673_PLAY_RING_BYTES   /* public single source of truth */
#define PROMPT_BUF_SIZE         (32 * 1024)
#define PROMPT_PATH_MAX         96
#define ENCODE_DATA_QUEUE_LEN   50
#define CIAS_TX_QUEUE_LEN       8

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

/* 播放引擎消息:引擎任务(play_engine_task)串行处理所有播放事件,
   外部生产者(RX/云流/书流/控制 API)只发消息、不直接访问播放状态。 */
enum {
    PM_GET = 1,      /* US673 请求播放数据(0x020a) */
    PM_TTS_END,      /* 0x020d */
    PM_FEED,         /* 云流/书流数据 */
    PM_CTRL,         /* 控制动作 */
    PM_PROMPT,       /* 提示音请求(data 为 prompt_request_t) */
};
enum {
    PC_SET_BOOK, PC_RESET_OWNER, PC_PLAY_END, PC_PLAY_RESET,
    PC_FORCE_END, PC_ARM_FOLLOWUP, PC_CLEAR_FOLLOWUP,
    PC_UPLINK_BEGIN, PC_UPLINK_CLEAR, PC_REPLY_ALL_SENT,
    PC_BOOK_ALL_SENT, PC_SET_PREBUF, PC_RECOVER, PC_DRAIN_TIMEOUT, PC_OTA_BEGIN,
};
typedef struct {
    uint8_t  type;
    uint16_t len;
    uint16_t ctrl;
    uint32_t arg;
    uint8_t  data[PLAY_DATA_MAX_LEN];
} play_msg_t;
#define PLAY_MSG_QUEUE_LEN  16

/* 播放引擎提示音阶段(状态机) */
typedef enum {
    PST_IDLE = 0,
    PST_STOPPING,   /* 已发 0x0217,等 0x020D */
    PST_STARTING,   /* 已发 0x0201,等 GET */
    PST_FEEDING,    /* 提示音数据喂送中 */
    PST_DRAINING,   /* 已发 0x020C,等 0x020D */
} prompt_stage_t;

#define CLOUD_DRAIN_WDT_US      (25 * 1000 * 1000)
#define CIAS_BOOK_PREBUF_MAX_HOLD_US     (20 * 1000 * 1000)  /* 降级起播上限；US673 GET 看门狗约 31 秒 */
#define BOOK_SILENCE_FRAMES     3
#define BOOK_MP3_FRAME_MAX      2048    /* frame-length cap (covers 320kbps/44.1k = 1045B); sil buffer sized to this */
#define BOOK_LEAD_SCAN_MAX      4096    /* stream-head frame-pair scan window (cross-feed accumulate) */
#define PROMPT_SILENCE_FRAMES   3
#define US673_POWER_PIN         GPIO_NUM_9

/* ── 全局状态(定义在 drv_us673.c) ──────────────────────────────────────── */
typedef struct {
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
    QueueHandle_t play_msg_queue;
    SemaphoreHandle_t tx_mutex;

    SemaphoreHandle_t play_mutex;   /* 仅工厂音频/回环路径使用(播放引擎内不取) */
    volatile play_state_t play;   /* RX hot path reads unlocked for prompt uplink gating */
    bool play_started;
    volatile bool version_query_pending;   /* 0x0516 handshake in progress */
    volatile bool us673_restarted;         /* one-shot; cleared by set_book/restart_pending */
    volatile bool wake_pending;            /* set in RX before async wake event; cleared by owner reset */
    volatile uint32_t owner_gen;
    volatile uint32_t round_gen;
    struct { uint8_t *buf; int head; int tail; volatile int used; } ring;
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
        volatile bool is_book;   /* 调用方线程(play_feed_book/is_book)读,引擎写 */
        bool book_lead_pending;
        int  book_skip;          /* remaining ID3v2 tag bytes to skip (cross-feed) */
        bool prebuffering;
        int  prebuffer_target;       /* playable-byte gate owned by ESP32; US673 only has a 40KB decoder cbuffer */
        int64_t prebuf_since;        /* first parked-GET time (us) during prebuffer; 0 = sentinel */
        bool followup_mic;
        bool prompt_follow_feed;   /* 提示音期间收到云 TTS，播完后续播 */
        bool prompt_resume_book;   /* 提示音临时抢占书流，播完后恢复 */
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
    SemaphoreHandle_t prompt_idle_sem;
    SemaphoreHandle_t prompt_arb_mutex;
    uint32_t          prompt_takeover_seq;
    uint32_t          prompt_takeover_active;
    int               prompt_takeover_pending;
    int               prompt_pending;

    TaskHandle_t rx_task;
    TaskHandle_t prompt_task;
    TaskHandle_t tx_task;
} drv_us673_state_t;

extern drv_us673_state_t s_g;
extern drv_us673_config_t s_cb;
extern drv_us673_prompt_takeover_cb_t s_prompt_takeover_cb;
extern drv_us673_prompt_done_cb_t s_prompt_done_cb;
extern void *s_prompt_cb_ctx;

/* US673 OTA frame bridge (registered by iot_us673_ota). */
extern drv_us673_ota_frame_cb_t s_ota_frame_cb;
extern void                    *s_ota_frame_ctx;

/* Local-flash bridge state. */
#define BRIDGE_IDLE_TIMEOUT_US  (30 * 1000000)   /* 30 s: covers US673 FINISH/bank-swap silence */
extern const uint8_t BRIDGE_EXIT_MAGIC[8];
extern volatile bool     s_bridge_active;
extern volatile int64_t  s_bridge_last_us;
extern uint8_t           s_bridge_exit_match;
extern drv_us673_host_sink_cb_t s_bridge_host_sink;

/* 播放引擎内部(定义在 drv_us673.c):供 cias_command_handler 等前置使用 */
void prompt_stage_set(prompt_stage_t st);
bool engine_post(uint8_t type, uint16_t ctrl, uint32_t arg,
                 const uint8_t *data, uint16_t len);
void engine_prompt_notify(prompt_request_t *req, drv_us673_prompt_done_reason_t reason);
bool play_serve_get_locked(void);
void play_data_write(const uint8_t *data, int len, bool require_book);
void play_ring_write(const uint8_t *data, int len);
bool cb_chat_active(void);
void drv_us673_encode_reset(void);
bool drv_us673_is_playing(void);

/* CIAS 协议层(定义在 drv_us673_cias.c) */
bool cias_tx(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf,
             bool ota_allowed, uint32_t owner_gen, TickType_t wait_ticks);
void cias_send(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf);
bool cias_send_ex(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf, bool ota_allowed);
bool cias_send_control_wait(uint16_t cmd, TickType_t wait_ticks);
bool cias_send_owner_control(uint16_t cmd, uint32_t owner_gen);
void cias_config_after_ready(void);
bool cias_queue_mic_stop(bool ota_allowed);
void cias_tx_task(void *arg);
void cias_rx_task(void *arg);
void drv_us673_power_on(void);
void drv_us673_power_off(void);

#ifdef __cplusplus
}
#endif
