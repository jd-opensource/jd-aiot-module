#include "drv_us673.h"

extern const char *TAG;   /* 定义在 drv_us673_cias.c */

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



/* 全局状态实例(类型/常量见 drv_us673_internal.h) */
drv_us673_state_t s_g;

drv_us673_config_t s_cb;
drv_us673_prompt_takeover_cb_t s_prompt_takeover_cb;
drv_us673_prompt_done_cb_t s_prompt_done_cb;
void *s_prompt_cb_ctx;

/* US673 OTA frame bridge (registered by iot_us673_ota; see drv_us673.h). */
drv_us673_ota_frame_cb_t s_ota_frame_cb;
void                    *s_ota_frame_ctx;

/* Local-flash bridge: raw byte pipe PC<->US673 (see drv_us673.h). Flags are
   volatile: written by any task, read on the RX task hot path. */
const uint8_t BRIDGE_EXIT_MAGIC[8] = {0x5E, 0x71, 0x3D, 0xB0, 0x0B, 0xE1, 0x17, 0x99};
volatile bool     s_bridge_active;
volatile int64_t  s_bridge_last_us;
uint8_t           s_bridge_exit_match;   /* matched exit-magic prefix len, kept across calls (split-safe) */
drv_us673_host_sink_cb_t s_bridge_host_sink;

static bool cb_audio_enabled(void)  { return s_cb.audio_enabled  ? s_cb.audio_enabled(s_cb.ctx)  : true; }
bool cb_chat_active(void)    { return s_g.chat_active ? true : (s_cb.chat_active ? s_cb.chat_active(s_cb.ctx) : false); }
static bool cb_multi_dialogue(void) { return s_cb.multi_dialogue ? s_cb.multi_dialogue(s_cb.ctx) : true; }
bool play_serve_get_locked(void);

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

void play_ring_write(const uint8_t *data, int len)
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

static bool play_ring_prepend(const uint8_t *data, int len)
{
    if (len <= 0 || s_g.ring.used + len > PLAY_RING_BUF_SIZE) {
        return false;
    }
    int tail = (s_g.ring.tail - len + PLAY_RING_BUF_SIZE) % PLAY_RING_BUF_SIZE;
    int first = PLAY_RING_BUF_SIZE - tail;
    if (first >= len) {
        memcpy(s_g.ring.buf + tail, data, len);
    } else {
        memcpy(s_g.ring.buf + tail, data, first);
        memcpy(s_g.ring.buf, data + first, len - first);
    }
    s_g.ring.tail = tail;
    s_g.ring.used += len;
    return true;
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
    int n = ++s_g.hang.no_ack;
    bool report = n >= CODEC_HANG_TIMEOUTS && !s_g.hang.reported;
    if (report) {
        s_g.hang.reported = true;
    }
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
    /* 引擎串行处理:定时器只发 GET 重试信号,不直接访问播放状态。 */
    engine_post(PM_GET, 0, 0, NULL, 0);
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

bool play_serve_get_locked(void)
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
                prompt_stage_set(PST_DRAINING);
            }
            return true;
        }
        if (cias_send_ex(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL, false)) {
            s_g.cloud.parked_get = false;
            s_g.play = PLAY_PROMPT_DRAIN;
            prompt_stage_set(PST_DRAINING);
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

void play_data_write(const uint8_t *data, int len, bool require_book)
{
    /* 引擎内调用(play_engine_task 串行),无需 play_mutex。 */
    if (!s_g.ring.buf || len <= 0 || len > PLAY_DATA_MAX_LEN) {
        return;
    }

    if (s_g.ota_running) {
        return;
    }
    if (require_book && !s_g.cloud.is_book) {
        return;
    }

    if (play_is_prompt(s_g.play)) {
        s_g.round_gen = s_g.owner_gen;   /* buffered stream belongs to the current post-wake round */
        play_ring_write(data, len);
        s_g.stat.in += len;
        /* 云 TTS 按数据到达恢复；书流由显式接管状态恢复。 */
        if (!require_book) {
            s_g.cloud.prompt_follow_feed = true;
        }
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
}

void drv_us673_play_feed_book(const uint8_t *data, int len)
{
    if (s_g.ota_running || !s_g.cloud.is_book || len <= 0 || len > PLAY_DATA_MAX_LEN) {
        return;
    }
    engine_post(PM_FEED, 1, 0, data, (uint16_t)len);
}

void drv_us673_play_feed(const uint8_t *data, int len)
{
    if (s_g.ota_running || len <= 0 || len > PLAY_DATA_MAX_LEN) {
        return;
    }
    engine_post(PM_FEED, 0, 0, data, (uint16_t)len);
}

void drv_us673_play_end(void)
{
    engine_post(PM_CTRL, PC_PLAY_END, 0, NULL, 0);
}

/* Poll GET_VERSION (250 ms, 5 s cap) for ready, then push codec config. */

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
    engine_post(PM_CTRL, PC_PLAY_RESET, 0, NULL, 0);
}

bool drv_us673_book_force_end(void)
{
    engine_post(PM_CTRL, PC_FORCE_END, 0, NULL, 0);
    return true;   /* 入队即视为已请求(引擎内幂等执行) */
}

/* Restart the play engine mid-round: 引擎内重建书流(0x0217+0x0201),清空
   残留状态并重 arm 预缓冲,使卡死的解码器从新 0x0201 重新锁定。 */
bool drv_us673_book_recover(void)
{
    if (!(s_g.cloud.is_book && s_g.play == PLAY_CLOUD &&
          s_g.round_gen == s_g.owner_gen)) {
        joyinside_log_warn(TAG, "book recover skipped: channel not held by book (play=%d gen=%u/%u)",
                 (int)s_g.play, (unsigned)s_g.round_gen, (unsigned)s_g.owner_gen);
        return false;
    }
    engine_post(PM_CTRL, PC_RECOVER, s_g.owner_gen, NULL, 0);
    return true;
}

void drv_us673_set_book(bool is_book)
{
    engine_post(PM_CTRL, PC_SET_BOOK, is_book ? 1 : 0, NULL, 0);
}

void drv_us673_set_book_prebuffer_bytes(int bytes)
{
    if (bytes <= 0) {
        bytes = DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES;
    } else if (bytes > DRV_US673_PLAY_RING_HIGH_WATER_BYTES) {
        bytes = DRV_US673_PLAY_RING_HIGH_WATER_BYTES;
    }
    engine_post(PM_CTRL, PC_SET_PREBUF, (uint32_t)bytes, NULL, 0);
}

void drv_us673_arm_book_followup(void)
{
    engine_post(PM_CTRL, PC_ARM_FOLLOWUP, 0, NULL, 0);
}

void drv_us673_clear_book_followup(void)
{
    engine_post(PM_CTRL, PC_CLEAR_FOLLOWUP, 0, NULL, 0);
}

bool drv_us673_is_book(void)
{
    return s_g.cloud.is_book;
}

bool drv_us673_book_owns_player(void)
{
    return s_g.cloud.is_book && s_g.play == PLAY_CLOUD &&
           s_g.round_gen == s_g.owner_gen;
}

void drv_us673_set_wake_enable(bool enable)
{
    if (s_g.ota_running) {
        return;
    }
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
        joyinside_log_err(TAG, "OTA 静默等待 UART 失败: %s", esp_err_to_name(err));
        return err;
    }
    uint8_t disabled = 0;
    bool wake_queued = cias_send_ex(BYLE_CODEC_SET_WAKE_ENABLE, DEF_FILL, 1, &disabled, true);
    bool mic_queued = cias_queue_mic_stop(true);
    bool stop_queued = cias_send_ex(BYLE_CODEC_INTERRUPT_TTS_PLAY, DEF_FILL, 0, NULL, true);
    if (!wake_queued || !mic_queued || !stop_queued) {
        xQueueReset(s_g.tx_queue);
        s_g.ota_running = false;
        xSemaphoreGive(s_g.tx_mutex);
        joyinside_log_err(TAG, "OTA 静默控制入队失败");
        return ESP_FAIL;
    }
    engine_post(PM_CTRL, PC_OTA_BEGIN, 0, NULL, 0);
    xSemaphoreGive(s_g.tx_mutex);
    drv_us673_encode_reset();
    joyinside_log_info(TAG, "US673 CIAS 已进入 OTA 静默");
    return ESP_OK;
}

void drv_us673_ota_resume(void)
{
    if (s_g.ota_running) {
        s_g.ota_running = false;
        drv_us673_set_wake_enable(s_g.wake_enable);
    }
}

void drv_us673_ota_abort(void)
{
    s_g.ota_running = false;
}

bool drv_us673_is_ota_running(void)
{
    return s_g.ota_running;
}

bool drv_us673_mic_stop(void)
{
    return cias_queue_mic_stop(false);
}

void drv_us673_reset_owner(void)
{
    engine_post(PM_CTRL, PC_RESET_OWNER, 0, NULL, 0);
}

bool drv_us673_is_playing(void)
{
    return s_g.play != PLAY_IDLE || s_g.ring.used > 0;
}

int drv_us673_pending_bytes(void)
{
    return s_g.ring.used;
}

void drv_us673_uplink_block_begin(void)
{
    engine_post(PM_CTRL, PC_UPLINK_BEGIN, 0, NULL, 0);
}

void drv_us673_reply_all_sent(void)
{
    engine_post(PM_CTRL, PC_REPLY_ALL_SENT, 0, NULL, 0);
}

/* Audiobook counterpart of reply_all_sent: marks the chapter body fully queued.
   Kept separate so a dialog-round TTS_COMPLETE can never END a book stream. */
void drv_us673_book_all_sent(void)
{
    engine_post(PM_CTRL, PC_BOOK_ALL_SENT, 0, NULL, 0);
}

/* One-shot restart report: true if US673 re-initialized mid-session since the
   last check (or since the book round started); consumes the record. */
bool drv_us673_wake_pending(void)
{
    return s_g.wake_pending;
}

void drv_us673_wake_acknowledge(void)
{
    s_g.wake_pending = false;
}

bool drv_us673_book_restart_pending(void)
{
    bool r = s_g.us673_restarted;
    s_g.us673_restarted = false;
    return r;
}

bool drv_us673_book_drain_timed_out(void)
{
    return s_g.cloud.drain_timed_out;
}

void drv_us673_uplink_block_clear(void)
{
    engine_post(PM_CTRL, PC_UPLINK_CLEAR, 0, NULL, 0);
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
    if (!s_g.running || !s_g.play_msg_queue) {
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
    if (!joined) {
        /* 普通提示音只临时抢占书流，不按用户唤醒中止下载。 */
        bool book_owner = s_g.cloud.is_book && s_g.play == PLAY_CLOUD &&
                          s_g.round_gen == s_g.owner_gen;
        if (book_owner && !prompt_takeover_begin(&req)) {
            (void)prompt_takeover_join(&req);
        }
    }

    /* Linearize enqueue with reset_owner: a wake after this point retires the
       queued request by advancing owner_gen. */
    if (s_g.ota_running) {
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
    bool queued = engine_post(PM_PROMPT, 0, 0, (const uint8_t *)&req, (uint16_t)sizeof(req));
    if (!queued) {
        joyinside_log_warn(TAG, "Play prompt: engine queue full, dropped %s", req.path);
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

/* ── 播放引擎(actor)──────────────────────────────────────────────────────
   所有播放事件由 play_engine_task 串行处理:外部生产者(RX 任务、云流/书流、
   控制 API)只发 play_msg 消息,不直接访问播放状态——play_mutex 因此可删。
   提示音播放为引擎内阶段状态机;云流/书流 feed 与 GET 响应沿用
   play_data_write/play_serve_get_locked(引擎内调用,无并发竞争)。 */

#define PROMPT_DEFERRED_MAX 4

static prompt_stage_t   s_prompt_stage = PST_IDLE;
static prompt_request_t s_prompt_req;
static prompt_request_t s_prompt_deferred[PROMPT_DEFERRED_MAX];
static int              s_prompt_deferred_head;
static int              s_prompt_deferred_tail;
static int              s_prompt_deferred_count;
static int              s_prompt_start_attempts;
static int64_t          s_prompt_stage_since;

void prompt_stage_set(prompt_stage_t st)
{
    s_prompt_stage = st;
    s_prompt_stage_since = esp_timer_get_time();
}

static bool engine_prompt_active(void)
{
    return s_prompt_stage != PST_IDLE;
}

/* 提示音终态通知(与调用方线程的 prompt_notify_done 同语义;仲裁计数由
   prompt_arb_mutex 保护——play_prompt 的 join/begin 在调用方线程)。 */
void engine_prompt_notify(prompt_request_t *req,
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

static bool engine_prompt_defer(const prompt_request_t *req)
{
    if (s_prompt_deferred_count >= PROMPT_DEFERRED_MAX) {
        joyinside_log_warn(TAG, "Prompt deferred queue full: %s", req->path);
        return false;
    }
    s_prompt_deferred[s_prompt_deferred_tail] = *req;
    s_prompt_deferred_tail = (s_prompt_deferred_tail + 1) % PROMPT_DEFERRED_MAX;
    s_prompt_deferred_count++;
    return true;
}

/* 引擎收到 PM_PROMPT:加载提示音文件并开始 0x0217 打断握手 */
static void engine_prompt_begin(prompt_request_t *req)
{
    if (req->owner_gen != s_g.owner_gen) {
        joyinside_log_info(TAG, "Prompt canceled before start: %s", req->path);
        engine_prompt_notify(req, DRV_US673_PROMPT_DONE_CANCELED);
        return;
    }
    int len = prompt_load_file(req->path);
    if (len <= 0) {
        engine_prompt_notify(req, DRV_US673_PROMPT_DONE_FAILED);
        return;
    }
    if (req->owner_gen != s_g.owner_gen) {
        joyinside_log_info(TAG, "Prompt canceled while loading: %s", req->path);
        engine_prompt_notify(req, DRV_US673_PROMPT_DONE_CANCELED);
        return;
    }
    bool resume_book = req->took_book && s_g.cloud.is_book &&
                       s_g.round_gen == s_g.owner_gen;
    if (s_g.play == PLAY_CLOUD) {
        if (resume_book) {
            /* 保留书缓冲，提示音期间继续下载并预缓冲。 */
            s_g.cloud.prompt_resume_book = true;
            s_g.cloud.prebuffering = true;
            s_g.cloud.prebuf_since = 0;
            prebuf_timer_disarm_locked();
        } else {
            play_ring_reset();
        }
        s_g.play_started = false;
    }
    s_g.play = PLAY_PROMPT_STOP;
    s_g.prompt.len = len;
    s_g.prompt.read = 0;
    s_prompt_req = *req;
    joyinside_log_info(TAG, "Prompt play: %s (%d bytes)", req->path, len);
    prompt_stage_set(PST_STOPPING);
    if (!cias_send_owner_control(BYLE_CODEC_INTERRUPT_TTS_PLAY, req->owner_gen)) {
        joyinside_log_warn(TAG, "Prompt stop control queue full: %s", req->path);
    }
}

static void book_ring_align_resume(void)
{
    int scan_len = s_g.ring.used;
    if (scan_len > BOOK_LEAD_SCAN_MAX) {
        scan_len = BOOK_LEAD_SCAN_MAX;
    }
    if (scan_len < 8) {
        return;
    }

    scan_len = play_ring_peek(s_g.prompt.buf, scan_len);
    int fs = 0;
    int frame_len = book_find_frame_pair(s_g.prompt.buf, scan_len, &fs);
    if (frame_len <= 0) {
        joyinside_log_warn(TAG, "Audiobook resume frame not found, feed raw");
        return;
    }
    uint8_t hdr[4];
    memcpy(hdr, s_g.prompt.buf + fs, sizeof(hdr));
    if (fs > 0) {
        play_ring_drop(fs);
    }

    int silence_len = frame_len * BOOK_SILENCE_FRAMES;
    for (int i = 0; i < BOOK_SILENCE_FRAMES; i++) {
        uint8_t *frame = s_g.prompt.buf + i * frame_len;
        memcpy(frame, hdr, sizeof(hdr));
        memset(frame + sizeof(hdr), 0, frame_len - sizeof(hdr));
    }
    if (!play_ring_prepend(s_g.prompt.buf, silence_len)) {
        joyinside_log_warn(TAG, "Audiobook resume silence prepend failed");
        return;
    }
    s_g.stat.in += silence_len;
    joyinside_log_info(TAG, "Audiobook resume aligned, drop=%d frame=%d silence=%d",
                       fs, frame_len, BOOK_SILENCE_FRAMES);
}

static bool engine_restore_book_after_prompt(void)
{
    bool restore = s_g.cloud.prompt_resume_book && s_g.cloud.is_book;
    s_g.cloud.prompt_resume_book = false;
    if (!restore) {
        return false;
    }

    if (s_g.ring.used > 0) {
        book_ring_align_resume();
    }
    s_g.play_started = s_g.ring.used > 0;
    s_g.play = s_g.play_started ? PLAY_CLOUD : PLAY_IDLE;
    if (s_g.play_started) {
        cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
    }
    return true;
}

static bool engine_prompt_start_next(void)
{
    while (s_prompt_deferred_count > 0) {
        prompt_request_t next = s_prompt_deferred[s_prompt_deferred_head];
        s_prompt_deferred_head = (s_prompt_deferred_head + 1) % PROMPT_DEFERRED_MAX;
        s_prompt_deferred_count--;
        engine_prompt_begin(&next);
        if (engine_prompt_active()) {
            return true;
        }
    }
    return false;
}

static void engine_prompt_cancel_deferred(void)
{
    while (s_prompt_deferred_count > 0) {
        prompt_request_t req = s_prompt_deferred[s_prompt_deferred_head];
        s_prompt_deferred_head = (s_prompt_deferred_head + 1) % PROMPT_DEFERRED_MAX;
        s_prompt_deferred_count--;
        engine_prompt_notify(&req, DRV_US673_PROMPT_DONE_CANCELED);
    }
    s_prompt_deferred_head = 0;
    s_prompt_deferred_tail = 0;
}

/* 引擎消息入队(非阻塞;RX 任务与控制 API 共用) */
bool engine_post(uint8_t type, uint16_t ctrl, uint32_t arg,
                        const uint8_t *data, uint16_t len)
{
    if (!s_g.play_msg_queue) {
        return false;
    }
    play_msg_t msg = {0};
    msg.type = type;
    msg.ctrl = ctrl;
    msg.arg = arg;
    if (len > 0 && data) {
        uint16_t n = len > PLAY_DATA_MAX_LEN ? PLAY_DATA_MAX_LEN : len;
        memcpy(msg.data, data, n);
        msg.len = n;
    }
    return xQueueSend(s_g.play_msg_queue, &msg, 0) == pdTRUE;
}

/* 引擎收到 PM_GET:推进提示音阶段并服务数据请求 */
static void engine_on_get(void)
{
    if (s_prompt_stage == PST_STARTING) {
        prompt_stage_set(PST_FEEDING);
        s_g.play = PLAY_PROMPT_FEED;
    }
    s_g.cloud.parked_get = true;
    if (s_g.play == PLAY_IDLE && !s_g.factory_tone) {
        joyinside_log_warn(TAG, "RX GET landed in IDLE (parked, not dropped)");
    }
    play_serve_get_locked();
}

/* 引擎收到 PM_TTS_END:推进提示音阶段;否则云流/收尾处理(原 play_on_tts_end) */
static void engine_on_tts_end(void)
{
    if (s_prompt_stage == PST_STOPPING) {
        /* 0x0217 确认:发 0x0201 起提示音 */
        prompt_stage_set(PST_STARTING);
        s_prompt_start_attempts = 0;
        if (!cias_send_owner_control(BYLE_CODEC_NET_PLAY_START_CODEC,
                                     s_prompt_req.owner_gen)) {
            joyinside_log_warn(TAG, "Prompt START control queue full: %s", s_prompt_req.path);
        }
        return;
    }
    /* 提示音播完确认(DRAINING):置阶段 IDLE 后走下方 PLAY_PROMPT_DRAIN 收尾,
       必须把 s_g.play 复位(IDLE/CLOUD)——否则 play_is_prompt 恒真,上行 PCM
       被抑制(唤醒后说话无反应)。 */
    bool prompt_played = (s_prompt_stage == PST_DRAINING);
    if (prompt_played) {
        prompt_stage_set(PST_IDLE);
    }
    /* 云流/其他(原 play_on_tts_end 逻辑) */
    bool start_cloud = false;
    bool cloud_done = false;
    bool open_followup_mic = false;
    s_g.hang.no_ack = 0;
    s_g.hang.reported = false;
    drain_wdt_disarm();
    switch (s_g.play) {
        case PLAY_PROMPT_STOP:
        case PLAY_PROMPT_FEED:
            break;   /* 提示音阶段由状态机推进 */
        case PLAY_PROMPT_DRAIN:
            s_g.prompt.len = 0;
            s_g.prompt.read = 0;
            if (s_g.cloud.prebuffering) {
                s_g.cloud.prebuf_since = 0;
            }
            engine_prompt_notify(&s_prompt_req, DRV_US673_PROMPT_DONE_PLAYED);
            prompt_played = false;
            if (engine_prompt_start_next()) {
                break;
            }
            if (!engine_restore_book_after_prompt()) {
                if (s_g.ring.used > 0 && s_g.cloud.prompt_follow_feed) {
                    s_g.play = PLAY_CLOUD;
                    s_g.play_started = true;
                    start_cloud = true;
                } else {
                    play_ring_reset();
                    s_g.play = PLAY_IDLE;
                    s_g.play_started = false;
                    cloud_try_release_uplink();
                }
            }
            s_g.cloud.prompt_follow_feed = false;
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
    if (start_cloud) {
        cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
    }
    if (open_followup_mic) {
        cias_send(BYLE_CODEC_SET_ENTER_WAKE_UP, DEF_FILL, 0, NULL);
        joyinside_log_info(TAG, "Post-book follow-up: mic opened without wake word");
    }
    if (prompt_played) {
        engine_prompt_notify(&s_prompt_req, DRV_US673_PROMPT_DONE_PLAYED);
    }
    if (cloud_done && s_cb.on_reply_finished) {
        s_cb.on_reply_finished(s_cb.ctx);
    }
}

/* 引擎收到 PM_FEED:云流/书流数据(msg.ctrl bit0=require_book) */
static void engine_feed(uint16_t feed_flags, const uint8_t *data, int len)
{
    play_data_write(data, len, (feed_flags & 1) != 0);
}

/* 引擎收到 PM_CTRL:播放控制动作 */
static void engine_ctrl(uint16_t ctrl, uint32_t arg)
{
    if (s_g.ota_running && ctrl != PC_OTA_BEGIN) {
        return;
    }
    switch (ctrl) {
    case PC_SET_BOOK: {
        bool is_book = arg != 0;
        prebuf_timer_disarm_locked();
        s_g.cloud.is_book = is_book;
        s_g.cloud.prebuffering = is_book;
        s_g.cloud.prebuffer_target = is_book ? DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES : 0;
        s_g.cloud.prebuf_since = 0;
        s_g.cloud.book_lead_pending = is_book;
        s_g.cloud.book_skip = 0;
        s_g.cloud.prompt_follow_feed = false;
        s_g.cloud.prompt_resume_book = false;
        book_lead_len = 0;
        if (is_book) {
            s_g.cloud.drain_timed_out = false;
            s_g.cloud.followup_mic = false;
            s_g.us673_restarted = false;
        } else {
            s_g.cloud.underrun = false;
        }
        break;
    }
    case PC_RESET_OWNER:
        if (engine_prompt_active()) {
            engine_prompt_notify(&s_prompt_req, DRV_US673_PROMPT_DONE_CANCELED);
            prompt_stage_set(PST_IDLE);
        }
        engine_prompt_cancel_deferred();
        s_g.owner_gen++;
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
        s_g.cloud.prompt_resume_book = false;
        s_g.wake_pending = false;
        break;
    case PC_PLAY_END:
        drain_wdt_disarm();
        prebuf_timer_disarm_locked();
        if (engine_prompt_active()) {
            s_g.play_started = false;
            break;
        }
        joyinside_log_info(TAG, "Play stats: in=%d out=%d drops=%d",
                 s_g.stat.in, s_g.stat.out, s_g.stat.drops);
        s_g.play_started = false;
        if (s_g.play == PLAY_CLOUD) {
            if (!s_g.cloud.end_sent) {
                cias_send(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL);
            }
            s_g.play = PLAY_IDLE;
            cloud_try_release_uplink();
            s_g.cloud.tts_done = false;
            s_g.cloud.book_eof = false;
            s_g.cloud.end_sent = false;
            s_g.cloud.parked_get = false;
        }
        break;
    case PC_PLAY_RESET:
        if (s_g.play == PLAY_CLOUD && s_g.round_gen == s_g.owner_gen) {
            play_ring_reset();
        } else if (s_g.round_gen != s_g.owner_gen) {
            joyinside_log_warn(TAG, "play_reset ignored: stale round (play=%d round_gen=%u owner_gen=%u)",
                     (int)s_g.play, (unsigned)s_g.round_gen, (unsigned)s_g.owner_gen);
        }
        break;
    case PC_ARM_FOLLOWUP:
        s_g.cloud.followup_mic = true;
        break;
    case PC_CLEAR_FOLLOWUP:
        s_g.cloud.followup_mic = false;
        break;
    case PC_UPLINK_BEGIN:
        s_g.cloud.hd_block = true;
        s_g.cloud.tts_done = false;
        s_g.cloud.book_eof = false;
        s_g.cloud.end_sent = false;
        s_g.cloud.parked_get = false;
        drain_wdt_disarm();
        break;
    case PC_UPLINK_CLEAR:
        s_g.cloud.hd_block = false;
        s_g.cloud.tts_done = false;
        s_g.cloud.book_eof = false;
        s_g.cloud.end_sent = false;
        s_g.cloud.parked_get = false;
        s_g.cloud.followup_mic = false;
        s_g.cloud.prompt_follow_feed = false;
        s_g.cloud.prompt_resume_book = false;
        drain_wdt_disarm();
        break;
    case PC_REPLY_ALL_SENT:
        s_g.cloud.tts_done = true;
        play_serve_get_locked();
        cloud_try_release_uplink();
        break;
    case PC_BOOK_ALL_SENT:
        s_g.cloud.book_eof = true;
        play_serve_get_locked();
        cloud_try_release_uplink();
        break;
    case PC_SET_PREBUF:
        if (s_g.cloud.is_book && arg > 0) {
            s_g.cloud.prebuffer_target = arg;
        }
        break;
    case PC_FORCE_END:
        if (!s_g.cloud.is_book || s_g.play != PLAY_CLOUD ||
            s_g.round_gen != s_g.owner_gen) {
            break;
        }
        if (!s_g.cloud.end_sent) {
            cias_send_control_wait(BYLE_CODEC_PLAY_DATA_END, pdMS_TO_TICKS(100));
        }
        play_ring_reset();
        drain_wdt_disarm();
        prebuf_timer_disarm_locked();
        s_g.play = PLAY_IDLE;
        s_g.play_started = false;
        s_g.cloud.is_book = false;
        s_g.cloud.prompt_resume_book = false;
        s_g.cloud.prebuffering = false;
        s_g.cloud.prebuf_since = 0;
        s_g.cloud.parked_get = false;
        s_g.cloud.underrun = false;
        s_g.cloud.tts_done = false;
        s_g.cloud.book_eof = false;
        s_g.cloud.end_sent = false;
        s_g.cloud.hd_block = false;
        break;
    case PC_RECOVER:
        if (!s_g.cloud.is_book || s_g.owner_gen != arg) {
            break;
        }
        joyinside_log_info(TAG, "book recover: restarting US673 play engine");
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
        s_g.cloud.book_skip = 0;
        book_lead_len = 0;
        s_g.cloud.book_lead_pending = true;
        cias_send_owner_control(BYLE_CODEC_INTERRUPT_TTS_PLAY, s_g.owner_gen);
        cias_send_owner_control(BYLE_CODEC_NET_PLAY_START_CODEC, s_g.owner_gen);
        break;
    case PC_DRAIN_TIMEOUT:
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
            joyinside_log_err(TAG, "Drain timeout: no 0x020d after END for %ds, forcing round reset",
                     CLOUD_DRAIN_WDT_US / 1000000);
            if (s_cb.on_reply_finished) {
                s_cb.on_reply_finished(s_cb.ctx);
            }
        }
        break;
    case PC_OTA_BEGIN:
        if (engine_prompt_active()) {
            engine_prompt_notify(&s_prompt_req, DRV_US673_PROMPT_DONE_CANCELED);
            prompt_stage_set(PST_IDLE);
        }
        engine_prompt_cancel_deferred();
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
        s_g.cloud.prompt_resume_book = false;
        s_g.cloud.prebuffering = false;
        s_g.cloud.prebuf_since = 0;
        s_g.cloud.followup_mic = false;
        s_g.cloud.book_lead_pending = false;
        s_g.cloud.book_skip = 0;
        book_lead_len = 0;
        break;
    default:
        break;
    }
}

/* 引擎定时检查:提示音阶段超时推进 */
static void engine_tick(void)
{
    if (s_prompt_stage == PST_IDLE) {
        return;
    }
    int64_t elapsed_ms = (esp_timer_get_time() - s_prompt_stage_since) / 1000;
    switch (s_prompt_stage) {
    case PST_STOPPING:
        if (elapsed_ms >= PROMPT_STOP_WAIT_MS) {
            play_ack_timeout_bump("prompt stop confirm timeout");
            s_g.play = PLAY_IDLE;
            s_g.play_started = false;
            s_g.prompt.len = 0;
            s_g.prompt.read = 0;
            s_g.cloud.parked_get = false;
            prompt_stage_set(PST_IDLE);
            engine_prompt_notify(&s_prompt_req, DRV_US673_PROMPT_DONE_FAILED);
            if (!engine_prompt_start_next()) {
                (void)engine_restore_book_after_prompt();
            }
        }
        break;
    case PST_STARTING:
        if (elapsed_ms >= PROMPT_START_GET_WAIT_MS) {
            if (++s_prompt_start_attempts < PROMPT_START_RETRY) {
                prompt_stage_set(PST_STARTING);
                if (!cias_send_owner_control(BYLE_CODEC_NET_PLAY_START_CODEC,
                                             s_prompt_req.owner_gen)) {
                    joyinside_log_warn(TAG, "Prompt START control queue full: %s", s_prompt_req.path);
                }
            } else {
                joyinside_log_warn(TAG, "Prompt START never got GET, US673 declined; back to IDLE");
                s_g.play = PLAY_IDLE;
                s_g.play_started = false;
                s_g.prompt.len = 0;
                s_g.prompt.read = 0;
                prompt_stage_set(PST_IDLE);
                engine_prompt_notify(&s_prompt_req, DRV_US673_PROMPT_DONE_FAILED);
                if (!engine_prompt_start_next() &&
                    !engine_restore_book_after_prompt()) {
                    play_ring_reset();
                }
            }
        }
        break;
    case PST_DRAINING:
        if (elapsed_ms >= PROMPT_DRAIN_WAIT_MS) {
            play_ack_timeout_bump("prompt play-done timeout");
            s_g.play = PLAY_IDLE;
            s_g.play_started = false;
            s_g.prompt.len = 0;
            s_g.prompt.read = 0;
            s_g.cloud.parked_get = false;
            prompt_stage_set(PST_IDLE);
            engine_prompt_notify(&s_prompt_req, DRV_US673_PROMPT_DONE_FAILED);
            if (!engine_prompt_start_next()) {
                (void)engine_restore_book_after_prompt();
            }
        }
        break;
    default:
        break;
    }
}

static void play_engine_task(void *arg)
{
    (void)arg;
    play_msg_t msg;
    while (s_g.running) {
        if (xQueueReceive(s_g.play_msg_queue, &msg, pdMS_TO_TICKS(20)) != pdPASS) {
            engine_tick();
            continue;
        }
        switch (msg.type) {
        case PM_GET:
            engine_on_get();
            break;
        case PM_TTS_END:
            engine_on_tts_end();
            break;
        case PM_FEED:
            engine_feed(msg.ctrl, msg.data, msg.len);
            break;
        case PM_CTRL:
            engine_ctrl(msg.ctrl, msg.arg);
            break;
        case PM_PROMPT: {
            prompt_request_t *req = (prompt_request_t *)msg.data;
            if (!engine_prompt_active()) {
                engine_prompt_begin(req);
            } else if (!engine_prompt_defer(req)) {
                engine_prompt_notify(req, DRV_US673_PROMPT_DONE_CANCELED);
            }
            break;
        }
        default:
            break;
        }
        engine_tick();
    }
    vTaskDelete(NULL);
}

/* ── command handling ────────────────────────────────────────────────────── */

static void drain_wdt_cb(void *arg)
{
    (void)arg;
    /* 引擎串行处理:看门狗只发超时消息,不直接访问播放状态。 */
    engine_post(PM_CTRL, PC_DRAIN_TIMEOUT, 0, NULL, 0);
}

bool drv_us673_get_last_wake_rms(float *rms)
{
    if (!rms || !s_g.wake_rms_valid) {
        return false;
    }
    *rms = s_g.wake_rms;
    return true;
}

/* ── init / deinit ───────────────────────────────────────────────────────── */

static void cias_free_resources(void)
{
    if (s_g.drain_wdt)       { esp_timer_stop(s_g.drain_wdt); esp_timer_delete(s_g.drain_wdt); s_g.drain_wdt = NULL; }
    if (s_g.prebuf_timer)    { esp_timer_stop(s_g.prebuf_timer); esp_timer_delete(s_g.prebuf_timer); s_g.prebuf_timer = NULL; }
    if (s_g.prompt_idle_sem) { vSemaphoreDelete(s_g.prompt_idle_sem); s_g.prompt_idle_sem = NULL; }
    if (s_g.play_msg_queue)  { vQueueDeleteWithCaps(s_g.play_msg_queue); s_g.play_msg_queue = NULL; }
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
    memset(&s_prompt_req, 0, sizeof(s_prompt_req));
    s_prompt_stage = PST_IDLE;
    s_prompt_deferred_head = 0;
    s_prompt_deferred_tail = 0;
    s_prompt_deferred_count = 0;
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
    s_g.play_mutex = xSemaphoreCreateMutex();   /* 仅工厂音频/回环路径使用(播放引擎内不取) */
    s_g.tx_mutex = xSemaphoreCreateMutex();
    s_g.play_msg_queue = xQueueCreateWithCaps(PLAY_MSG_QUEUE_LEN, sizeof(play_msg_t), MALLOC_CAP_SPIRAM);
    s_g.prompt_arb_mutex = xSemaphoreCreateMutex();
    s_g.prompt_idle_sem = xSemaphoreCreateBinary();
    if (!s_g.encode_queue || !s_g.tx_queue || !s_g.ring.buf || !s_g.send_scratch ||
        !s_g.prompt.buf || !s_g.audio_ready_sem || !s_g.play_mutex || !s_g.tx_mutex ||
        !s_g.play_msg_queue || !s_g.prompt_arb_mutex || !s_g.prompt_idle_sem) {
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
        .name = "play_engine", .fn = play_engine_task, .stack_bytes = APP_TASK_STACK_CIAS_PROMPT,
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
