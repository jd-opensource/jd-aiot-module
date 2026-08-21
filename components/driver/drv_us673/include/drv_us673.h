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

#include "esp_err.h"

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
    DRV_US673_PROMPT_DONE_PLAYED = 0,
    DRV_US673_PROMPT_DONE_FAILED,
    DRV_US673_PROMPT_DONE_CANCELED,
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
bool drv_us673_get_last_wake_rms(float *rms);     /*!< 0x0102 wake-energy RMS (normalized 0..1); false if US673 sent none */
esp_err_t drv_us673_ota_begin(void);               /*!< Exclusively quiesce CIAS audio and enter US673 OTA mode */
void drv_us673_ota_abort(void);                     /*!< Clear the OTA gate only when the OTA worker never started */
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

#ifdef __cplusplus
}
#endif
