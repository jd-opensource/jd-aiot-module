/*
 * drv_us673.h — US673 voice co-processor driver (CIAS protocol over UART2).
 *
 * The ESP32 talks to the US673 chip over UART2 (1 Mbps) using framed CIAS
 * messages. This driver owns that link: frame TX/RX, US673 power, the single
 * downstream player channel with its ownership arbitration (prompt / cloud TTS
 * / audiobook are the three producers), the upstream (record) opus queue, and
 * wake-word reporting.
 *
 * OWNERSHIP / ARBITRATION (the project's most delicate concurrency contract):
 *   There is exactly ONE US673 player. Prompt playback preempts; cloud/book
 *   feed a 2 MB PSRAM ring that US673 pulls via GET. Every abort/finish entry
 *   must re-check whether it still owns the channel before resetting it.
 *   The behavioural rules are preserved verbatim from the original firmware;
 *   see the project knowledge base (lessons: play-channel ownership, EOF,
 *   half-duplex, GET pull-loop) before changing any of it.
 *
 * DECOUPLING: this driver depends on no cloud/session module. Session-specific
 * decisions (is a dialog active? full-duplex? mic enabled?) and notifications
 * (wake, uplink-ready, reply-finished) are supplied by the owner as callbacks
 * in drv_us673_config_t.
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Owner-supplied callbacks (dependency inversion)
 *
 *         All callbacks are optional (NULL is treated as a safe default noted
 *         per field). They run on the driver's RX or player context, so they
 *         MUST be short and non-blocking.
 */
typedef struct {
    void (*on_wake)(void *ctx);                              /*!< US673 reported a wake word */
    void (*on_uplink_ready)(void *ctx);                      /*!< One opus packet was queued for uplink */
    void (*on_reply_finished)(void *ctx);                    /*!< A cloud reply finished playing (0x020d) */
    bool (*audio_enabled)(void *ctx);                        /*!< Mic/wake enabled? Default (NULL): true */
    bool (*chat_active)(void *ctx);                          /*!< In a dialog session? Default (NULL): false */
    bool (*multi_dialogue)(void *ctx);                       /*!< Full-duplex dialog? Default (NULL): true */
    void  *ctx;                                              /*!< Passed to every callback */
} drv_us673_config_t;

/**
 * @brief  Initialise the US673 link: UART2, tasks, buffers, and power US673 up
 *
 * @note   Allocates the 2 MB play ring and 32 KB prompt buffer in PSRAM.
 *         Blocks briefly probing US673 readiness (bounded ~5 s).
 *
 * @param[in]  config  Callback set; may be NULL for all-default behaviour.
 *                     The struct is copied; the caller need not keep it.
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_STATE If already initialised
 *       - ESP_ERR_NO_MEM        If a buffer/queue/task could not be created
 *       - ESP_FAIL             If the UART driver failed to install
 */
esp_err_t drv_us673_init(const drv_us673_config_t *config);

/**
 * @brief  Tear down the link and free all resources
 */
void drv_us673_deinit(void);

/* ── Prompt playback (highest-priority producer) ─────────────────────────── */

/**
 * @brief  Queue a local prompt for playback (preempts current playback)
 *
 * @note   Asynchronous: enqueues the path only, no file IO on the caller.
 *         The name is a bare file under the voice mount, e.g. "hello.mp3"
 *         is opened as "/v/hello.mp3".
 *
 * @param[in]  name  Prompt file name (no path), e.g. "wifi_connecting.mp3"
 *
 * @return true if enqueued; false if not initialised, bad name, or queue full
 */
bool drv_us673_play_prompt(const char *name);

/* ── Streaming producers (cloud TTS / audiobook) ─────────────────────────── */

/* Max payload accepted by a single drv_us673_play_feed() call (== the CIAS
   wire data cap). Producers MUST split larger buffers into chunks of at most
   this many bytes; over-length feeds are silently dropped. Single source of
   truth for svc_ai_cloud's BINARY-frame chunking. */
#define DRV_US673_FEED_MAX_LEN  1024

/* Downstream play ring capacity in bytes (PSRAM). Exposed as the single source
   of truth so streaming producers (audiobook) can derive their high-water mark
   from the real ring size instead of hard-coding it. The .c mirrors its internal
   PLAY_RING_BUF_SIZE onto this. */
#define DRV_US673_PLAY_RING_BYTES  (2 * 1024 * 1024)

void drv_us673_play_feed(const uint8_t *data, int len);       /*!< Feed cloud TTS mp3 to the ring (chunks ≤ DRV_US673_FEED_MAX_LEN) */
void drv_us673_play_feed_book(const uint8_t *data, int len);  /*!< Feed audiobook mp3 (dropped if not in book mode) */
void drv_us673_play_end(void);                                /*!< Signal end of the current stream */
void drv_us673_play_reset(void);                              /*!< Clear the downstream ring buffer */
void drv_us673_reset_owner(void);                             /*!< Wake/barge-in: reset player ownership to IDLE */
bool drv_us673_is_playing(void);                              /*!< True while US673 still has audio to play */
int  drv_us673_pending_bytes(void);                           /*!< Bytes buffered but not yet pulled (backpressure) */
void drv_us673_set_book(bool is_book);                        /*!< Mark this playback round as audiobook */
bool drv_us673_is_book(void);                                 /*!< True if the current round is audiobook */
void drv_us673_arm_book_followup(void);                       /*!< Arm mic-open after the post-book reply finishes */

/* ── Half-duplex uplink gate + reply-completion signalling ───────────────── */

void drv_us673_uplink_block_begin(void);   /*!< ASR final (single-turn): suppress uplink until reply plays out */
void drv_us673_reply_all_sent(void);       /*!< TTS complete: reply fully queued; finish once ring drains */
void drv_us673_uplink_block_clear(void);   /*!< Wake/exit: force-clear the uplink suppression */

/**
 * @brief  Push the current dialog-session state down to the driver
 *
 * @note   Stored as a driver-owned volatile bool and read on the RX hot path
 *         to gate uplink PCM. When false, upstream PCM from US673 is dropped
 *         (guards against a US673 whose mic stayed open across an ESP32-only
 *         restart). Takes priority over the chat_active config callback, which
 *         remains a fallback. Cheap: single-byte store, no lock.
 */
void drv_us673_set_chat_active(bool active);

/**
 * @brief  Whether the current dialog is full-duplex (multi-turn)
 *
 * @note   Reads the driver-owned SoT field s_g.multi_dialogue: seeded from the
 *         multi_dialogue config callback at init (so a CONFIG_DIALOGUE_MULITI
 *         build defaults multi-turn, single-turn otherwise), then mutated only
 *         via drv_us673_set_multi_dialogue(). Single source of truth for the
 *         session layer's single-turn wake-word dedup (it needs the same notion
 *         of "single-turn" the RX uplink gate uses).
 *
 * @return true for full-duplex/multi-turn, false for half-duplex single-turn
 */
bool drv_us673_is_multi_dialogue(void);

/**
 * @brief  Override the full-duplex/single-turn mode at runtime
 *
 * @note   Mirrors the wake-enable SoT pattern: drv_us673_init seeds the mode
 *         from the config callback (so a CONFIG_DIALOGUE_MULITI build defaults
 *         multi-turn), and this call is the sole runtime mutator thereafter.
 *         The factory command 0x0F08 uses it to toggle single/multi-turn on
 *         the production line without a rebuild. Stored as a driver-owned
 *         volatile bool read unlocked on the RX hot path (single-byte store).
 *         Pass true for full-duplex/multi-turn, false for half-duplex single-turn.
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
void drv_us673_set_wake_enable(bool enable);      /*!< false suppresses KWS wake on US673 */
bool drv_us673_get_wake_enable(void);             /*!< current mic/wake-enable state (audio_enable SoT) */
void drv_us673_set_ota_running(bool running);     /*!< mark US673 OTA in progress: suppresses wake + prompts (drv-owned SoT) */
bool drv_us673_is_ota_running(void);              /*!< current OTA-in-progress state (rx path reads unlocked) */
void drv_us673_mic_stop(void);                    /*!< Stop recording at the source (CIAS EXIT_WAKE_UP); non-blocking */
void drv_us673_power_on(void);                    /*!< IO9 low = on */
void drv_us673_power_off(void);                   /*!< IO9 high = off (latched through deep sleep) */

/* ── Factory audio test (production line) ────────────────────────────────────
 *
 * Drives the US673 speaker/mic for line testing. The tone/loopback data is
 * generated on demand as US673 GETs pull it (see the factory branch of the
 * player). Wake reporting is suppressed while a factory mode is active.
 */

/**
 * @brief  Enter/leave a factory audio test mode
 *
 * @note   mode 0 (off) power-cycles the US673 and restores the normal MP3/OPUS
 *         codec config — it blocks ~1 s, so callers should answer any transport
 *         response first. Modes 1-3 return promptly.
 *
 * @param[in]  mode  0=off (restore normal), 1=1 kHz tone, 2=silence (noise
 *                   floor), 3=MIC->SPK loopback
 */
void drv_us673_factory_audio(int mode);

/* ── US673 firmware OTA frame bridge (dependency inversion) ──────────────────
 *
 * The US673 firmware is upgraded over the same CIAS/UART2 link using the 0x05xx
 * command range. The OTA protocol state machine lives in the IoT-cloud service
 * (iot_us673_ota), not here — this driver only lends it the raw frame channel:
 *   - send arbitrary CIAS frames (drv_us673_cias_send_raw), and
 *   - route inbound 0x05xx frames to a registered handler.
 * Keeps the driver free of esp_ota/partition/OTA-task dependencies.
 */

/**
 * @brief  Inbound-frame handler for the US673 OTA command range (0x05xx)
 *
 * @note   Runs on the driver's RX task context, so it MUST be short and
 *         non-blocking (the OTA engine just enqueues the frame to its own queue).
 *
 * @param[in]  cmd   CIAS command id
 * @param[in]  data  Frame payload (valid only during the call), or NULL if none
 * @param[in]  len   Payload length
 * @param[in]  ctx   The ctx passed to drv_us673_set_ota_frame_handler()
 */
typedef void (*drv_us673_ota_frame_cb_t)(uint16_t cmd, const uint8_t *data, uint16_t len, void *ctx);

/**
 * @brief  Send a raw CIAS frame (used by the US673 OTA engine)
 *
 * @note   Enqueued to the shared TX queue (multi-producer safe, non-blocking).
 *         A full queue drops the frame; the OTA engine re-sends on its retry
 *         timer, so drops self-heal.
 *
 * @param[in]  cmd   CIAS command id
 * @param[in]  data  Payload bytes (may be NULL if len is 0)
 * @param[in]  len   Payload length (<= DRV_US673_FEED_MAX_LEN)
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
 * For upgrading the US673 firmware from a PC tool: the ESP32 becomes a
 * transparent byte pipe between the PC (native USB, owned by drv_at_uart) and
 * the US673 (UART2). While bridged, all ESP32 logging is silenced and this
 * driver's own CIAS frames are suppressed, so the two directions carry only raw
 * bytes. The bridge auto-exits (esp_restart) after ~30 s with no byte activity,
 * or when the PC sends the 8-byte exit magic.
 *
 * The two directions are wired by the owning service (see drv_us673.h /
 * drv_at_uart.h seams), keeping both drivers dependent only on app_core:
 *   PC -> US673:  drv_at_uart's USB-JTAG task -> drv_us673_bridge_forward()
 *   US673 -> PC:  this driver's RX task -> the registered host sink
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
