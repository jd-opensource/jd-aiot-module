/*
 * ai_book.c — audiobook playback controller. See ai_book.h.
 *
 * Clean-room port of joyinside_book.c onto the frozen driver/session contracts:
 *   cias_send_book_data      -> drv_us673_play_feed_book   (is_book-gated)
 *   cias_play_pending_bytes -> drv_us673_pending_bytes
 *   cias_play_is_active     -> drv_us673_is_playing
 *   cias_play_data_reset    -> drv_us673_play_reset       (generation latch, lesson #1)
 *   cias_send_play_data_end-> drv_us673_play_end
 *   cias_cloud_tts_done     -> drv_us673_reply_all_sent   (EOF drain, lesson #2)
 *   cias_play_set_book      -> drv_us673_set_book
 *   cias_hd_block_begin     -> drv_us673_uplink_block_begin
 *   cias_message_send(EXIT) -> drv_us673_mic_stop         (source stop, lesson #6)
 *   cias_arm_book_followup  -> drv_us673_arm_book_followup
 *   audio_message_book_*    -> ai_outbound_book_*         (shares the session mid)
 *   joyinside_book_ping     -> ai_outbound_book_ping
 *   set_chat_timer(true)    -> ai_chat_timer_tick
 *   joyinside_reconnecting  -> ai_reconnect_is_pending
 */

#include "ai_book.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "joyinside_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_wifi.h"            /* RSSI for the download-health log */
#include "esp_http_client.h"     /* chapter MP3 streaming */
#include "esp_crt_bundle.h"      /* https (360buyimg) TLS via IDF cert bundle */

#include "app_mem.h"
#include "app_task.h"
#include "app_task_prio.h"

#include "drv_us673.h"
#include "ai_outbound.h"
#include "ai_chat_timer.h"
#include "ai_reconnect.h"
#include "ai_ws_client.h"

static const char *TAG = "ai_book";

#define BOOK_PING_INTERVAL_MS   1000        /* keepalive period (protocol requires <=2s) */
/* Hysteresis burst dual water marks (lesson #20): HIGH frees the network
   (go idle); LOW re-opens a Range burst. HIGH leaves a 128 KB over-shoot margin
   and must stay > driver pre-buffer threshold; LOW must cover reconnect +
   burst-refill latency. */
#define BOOK_RING_HIGH_WATER    (DRV_US673_PLAY_RING_BYTES - 128 * 1024)
#define BOOK_RING_LOW_WATER     (512 * 1024)
#define BOOK_TTS_WAIT_START_MS  5000        /* protocol grace for the first lead-in TTS frame */
#define BOOK_TTS_WAIT_END_MS    60000       /* max wait for the lead-in TTS / residual audio to finish */
/* Max wait for US673 to drain the ring after EOF (upper bound; returns early once drained). */
#define BOOK_DRAIN_WAIT_MS      ((DRV_US673_PLAY_RING_BYTES / 8192) * 1000 + 20000)
#define BOOK_POLL_MS            100
#define BOOK_IDLE_NODRAIN_MS    15000       /* idle no-consumption warn interval (warn only) */
#define BOOK_IDLE_RECOVER_MS    60000       /* idle no-drain hard timeout -> restart US673 play engine (self-heal) */
#define BOOK_RECOVER_MAX        2           /* self-heal attempts per idle episode, then give up the round */
#define BOOK_DL_RESUME_DELAY_MS 300         /* back-off before a resume reconnect */
#define BOOK_DL_MAX_STALL       3           /* consecutive "resume with no progress" limit -> give up */
/* Active stall reconnect: buffer near-empty + download barely progressing for
   ABORT_MS -> drop the connection so the outer loop resumes by Range. */
#define BOOK_DL_STALL_ABORT_MS      4000
#define BOOK_DL_STALL_PROGRESS_MIN  (16 * 1024)   /* < this in the window (<4KB/s) counts as "no progress" */
#define BOOK_DL_STALL_LOW_WATER     (16 * 1024)   /* and playout below this (near underrun) to trigger */
#define BOOK_PING_FAIL_MAX      3           /* consecutive keepalive send failures -> WS session dead, stop */

#define BOOK_DL_LOG_MS          2000        /* download-health log interval (time-driven, not per-read) */
/* Playback-end waits on APP_EVT_AI_REPLY_FINISHED with a recheck fallback
   (event is best-effort, doesn't cover prompt-only residual playback). */
#define BOOK_WAIT_RECHECK_MS    500

/* HTTPS read granularity. 2KB choked TLS: per-read decrypt overhead dominated
   and shrank the TCP window -> CDN backed off -> ~10KB/s decay until underrun.
   8KB amortizes decrypt and keeps the window open. */
#define BOOK_DL_READ_BUF        8192

typedef enum {
    BOOK_IDLE = 0,
    BOOK_WAIT_TTS,     /* waiting for the lead-in TTS / residual audio to play out */
    BOOK_STREAMING,    /* HTTP-streaming the chapter body */
} book_state_t;

/* ── Play control state machine ──
 * state/pending/stop_req/stop_by_wake guarded by _b.lock; every transition
 * inside the lock. Exceptions: book task hot path reads them as volatile
 * polls (no per-chunk lock); ping worker may set stop_req=true lock-free
 * (single bool, one-way, cleared at cycle start). */
static struct {
    char *id;
    char *chapter_id;
    char *url;
    bool  include_tts;

    volatile book_state_t state;   /* migrations written inside _b.lock; hot path/ping read only */
    bool pending;                  /* new chapter queued, book task not yet picked it up */
    volatile bool stop_req;        /* abort the current playback (wake / cloud stop / chapter switch) */
    volatile bool stop_by_wake;    /* abort was wake-triggered (channel already taken over — latch) */
    int  ping_fail;                /* consecutive keepalive send failures */
    int64_t start_ms;              /* body playback start time (for progress) */

    /* Keepalive: private one-shot esp_timer, re-armed after each send. Callback
       only gives ping_sem; blocking WS write lives on book_ping_task (lesson #15). */
    esp_timer_handle_t ping_timer;
    SemaphoreHandle_t  ping_sem;
    SemaphoreHandle_t  start_sem;  /* wakes the book task to begin a cycle (real work gated by pending) */
    SemaphoreHandle_t  lock;
    TaskHandle_t       task;
    bool inited;
    volatile uint32_t tts_audio_seq;  /* bumped by each WS binary TTS frame; book task reads lock-free */
    uint32_t pending_tts_base_seq;     /* tts_audio_seq snapshot when AUDIO_BOOK_PLAY arms a round */

    /* ── Resume-from-breakpoint (wake barge-in -> replay from where playout was) ── */
    long start_off;                /* this cycle's start byte offset: 0=head, >0=Range resume */
    volatile long dl_pos;          /* cumulative download position; recv_cb single-writer, on_wake reads only */
    bool  dl_paused;               /* hysteresis burst pause; book-task-only, no lock */
    bool  resume_pending;          /* wake-abort left a resume pending (the 3 strings + off guarded by _b.lock) */
    char *resume_url;
    char *resume_id;
    char *resume_cid;
    long  resume_off;
} _b;

static void book_ping_rearm(void);

static inline int64_t book_now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* app_mem-backed strdup (control-struct strings live in internal RAM). */
static char *book_strdup(const char *s)
{
    if (!s) {
        return NULL;
    }
    size_t n = strlen(s) + 1;
    char *p = (char *)app_mem_alloc(n);
    if (p) {
        memcpy(p, s, n);
    }
    return p;
}

static void book_wake_waiter(void)
{
    if (_b.task) {
        xTaskNotifyGive(_b.task);
    }
}

/* ---- Uplink stop report: compute progress and send AUDIO_BOOK_STOP ---- */
static void book_send_stop(const char *id, const char *cid, bool finish)
{
    int progress = (int)((book_now_ms() - _b.start_ms) / 1000);
    if (progress < 0) {
        progress = 0;
    }
    joyinside_log_info(TAG, "send STOP: id=%s cid=%s progress=%ds finish=%d (wake=%d)",
             id, cid, progress, finish, _b.stop_by_wake);
    ai_outbound_book_stop(id, cid, progress, finish);
    /* Arm a one-shot mic-open: cloud usually opens a dialog right after a book
       stops, so once its reply plays out (0x020d) CIAS opens the mic without a
       wake word. Wake-abort skips it (US673 already recording from KWS). */
    if (!_b.stop_by_wake) {
        drv_us673_arm_book_followup();
    }
}

typedef struct { long pos; int content_len; } book_dl_ctx_t;

/* One download-health line: live rate / buffer margin & trend / WiFi / progress,
   about once per BOOK_DL_LOG_MS while HTTP data is arriving. */
static void book_dl_health_log(const book_dl_ctx_t *dctx)
{
    static int64_t last_ms = 0;
    static long    last_pos = 0;
    static int     last_used = -1;
    int64_t now = book_now_ms();
    if (last_ms != 0 && now - last_ms < BOOK_DL_LOG_MS) {
        return;
    }

    int64_t dt = now - last_ms;
    long dpos = dctx->pos - last_pos;   /* pos rewind (chapter switch/resume start) -> clamp to 0 */
    if (dpos < 0) {
        dpos = 0;
    }
    int kbps = (last_ms != 0 && dt > 0) ? (int)((long long)dpos * 1000 / 1024 / (long long)dt) : 0;
    int used = drv_us673_pending_bytes();
    const char *trend = (last_used < 0) ? "-" : (used > last_used + 4096 ? "^" : (used < last_used - 4096 ? "v" : "="));
    /* Health by absolute buffer (~playable seconds), not % of the (2 MB) high water. */
    const char *health = (used >= 256 * 1024) ? "ok" : (used >= 96 * 1024 ? "low" : "crit");
    int prog = (dctx->content_len > 0) ? (int)((long long)dctx->pos * 100 / dctx->content_len) : -1;
    long played = dctx->pos - used;
    if (played < 0) {
        played = 0;
    }
    int play_prog = (dctx->content_len > 0) ? (int)((long long)played * 100 / dctx->content_len) : -1;
    wifi_ap_record_t ap = {0};
    int rssi = (esp_wifi_sta_get_ap_info(&ap) == 0) ? ap.rssi : 0;

    last_ms = now;
    last_pos = dctx->pos;
    last_used = used;
    joyinside_log_info(TAG, "dl %d%% play %d%% (%ld/%dKB) | %dKB/s | buf %dKB/%dKB %s%s | %ddBm",
             prog, play_prog, dctx->pos / 1024, dctx->content_len / 1024,
             kbps, used / 1024, BOOK_RING_HIGH_WATER / 1024, trend, health, rssi);
}

/* ---- HTTP stream callback: feed each chunk (<=DRV_US673_FEED_MAX_LEN) to US673,
        with backpressure + abort checks ---- */
static int book_http_recv_cb(book_dl_ctx_t *dctx, unsigned char *buf, int len, int offset, int content_length)
{
    int sent = 0;
    while (sent < len) {
        if (_b.stop_req) {
            return -1;   /* wake / stop: abort the stream */
        }
        int chunk = (len - sent) > DRV_US673_FEED_MAX_LEN ? DRV_US673_FEED_MAX_LEN : (len - sent);
        drv_us673_play_feed_book(buf + sent, chunk);   /* is_book-gated: residuals dropped after wake/stop */
        sent += chunk;
    }
    if (dctx) {
        dctx->pos = (long)offset + len;   /* offset = cumulative start of this block; Range resumes from it */
        /* Store raw download position, not "download - backlog": after EOF this
           cb stops firing, so a stored delta would freeze at EOF (US673 still
           draining); on_wake computes dl_pos - pending live. */
        _b.dl_pos = dctx->pos;
        if (dctx->content_len < 0) {
            dctx->content_len = offset + content_length;   /* first block gives the true total */
        }
        book_dl_health_log(dctx);

        /* Active stall reconnect: buffer near-empty AND download barely
           progressing -> abort (not stop_req); the outer loop resumes by Range. */
        static int64_t s_prog_ms = 0;
        static long    s_prog_pos = 0;
        int64_t now = book_now_ms();
        if (dctx->pos < s_prog_pos || (dctx->pos - s_prog_pos) >= BOOK_DL_STALL_PROGRESS_MIN) {
            s_prog_pos = dctx->pos;   /* real progress (or rewind) -> refresh baseline */
            s_prog_ms = now;
        } else if (s_prog_ms && (now - s_prog_ms) >= BOOK_DL_STALL_ABORT_MS &&
                   drv_us673_pending_bytes() < BOOK_DL_STALL_LOW_WATER) {
            joyinside_log_warn(TAG, "stall detected (buf near-empty, ~no progress %lldms), abort & resume by Range",
                     (long long)(now - s_prog_ms));
            s_prog_pos = dctx->pos;
            s_prog_ms = now;
            return -1;   /* non-stop_req abort -> book_task takes the Range-resume branch */
        }
    }
    /* Hysteresis burst: buffer hit HIGH -> pause + tear connection to idle;
       book_task waits for LOW then Range-bursts. Judged after the whole block
       (over-shoot <=1 chunk; HIGH's 128 KB margin absorbs it). */
    if (drv_us673_pending_bytes() >= BOOK_RING_HIGH_WATER) {
        _b.dl_paused = true;
        return -1;
    }
    return 0;
}

/* esp_http_client stream: Range-resume from range_start, feed each block to the
   recv callback. Returns 0 = segment fully downloaded; <0 = connect/read error /
   aborted by callback -> outer Range-resume reconnect. */
static int book_http_download(const char *url, long range_start, book_dl_ctx_t *dctx)
{
    esp_http_client_config_t cfg = {
        .url               = url,
        .timeout_ms        = 15000,
        .buffer_size       = BOOK_DL_READ_BUF,
        .crt_bundle_attach = esp_crt_bundle_attach,   /* verify https (360buyimg) via IDF cert bundle */
        .keep_alive_enable = false,                   /* one connection per segment */
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        return -1;
    }

    char *buf = (char *)app_mem_alloc(BOOK_DL_READ_BUF);
    int ret = -1;
    if (!buf) {
        joyinside_log_err(TAG, "OOM read buffer");
        goto cleanup;
    }

    if (range_start > 0) {
        char range[40];
        snprintf(range, sizeof(range), "bytes=%ld-", range_start);
        esp_http_client_set_header(client, "Range", range);
    }

    if (esp_http_client_open(client, 0) != ESP_OK) {
        joyinside_log_warn(TAG, "open failed (from=%ld)", range_start);
        goto cleanup;
    }

    int64_t clen = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status < 200 || status >= 300) {
        joyinside_log_warn(TAG, "http status=%d (from=%ld)", status, range_start);
        goto cleanup;
    }
    /* A resume MUST get 206: a server ignoring Range and sending 200 from the
       head would misalign against already-downloaded bytes -> fail, give up. */
    if (range_start > 0 && status != 206) {
        joyinside_log_warn(TAG, "resume expected 206 but got %d, abort", status);
        goto cleanup;
    }
    if (clen <= 0) {   /* no Content-Length (chunked/unknown): fail (lesson #8) */
        joyinside_log_warn(TAG, "no Content-Length (clen=%lld), abort", (long long)clen);
        goto cleanup;
    }

    long cur = (range_start > 0) ? range_start : 0;
    while (1) {
        if (_b.stop_req) {
            goto cleanup;
        }
        int r = esp_http_client_read(client, buf, BOOK_DL_READ_BUF);
        if (r < 0) {
            goto cleanup;   /* read error/timeout */
        }
        if (r == 0) {       /* connection ended: complete = clean EOF; else mid-stream drop */
            ret = esp_http_client_is_complete_data_received(client) ? 0 : -1;
            goto cleanup;
        }
        if (book_http_recv_cb(dctx, (unsigned char *)buf, r, (int)cur, (int)clen) != 0) {
            goto cleanup;   /* callback asked to abort (wake/stop/burst/stall) */
        }
        cur += r;
    }

cleanup:
    if (buf) {
        app_mem_free(buf);
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ret;
}

static bool book_wait_tts_audio(uint32_t base_seq, int timeout_ms)
{
    int64_t deadline = book_now_ms() + timeout_ms;
    while (!_b.stop_req && _b.tts_audio_seq == base_seq) {
        int64_t left = deadline - book_now_ms();
        if (left <= 0) {
            break;
        }
        TickType_t ticks = pdMS_TO_TICKS((uint32_t)left);
        (void)ulTaskNotifyTake(pdTRUE, ticks > 0 ? ticks : 1);
    }
    return !_b.stop_req && _b.tts_audio_seq != base_seq;
}

/* Wait until player inactive (or timeout/abort). Returns whether cut short by
   stop_req. Event-assisted: APP_EVT_AI_REPLY_FINISHED wakes immediately, the
   bounded recheck covers dropped events + prompt-only residual playback. */
static bool book_wait_inactive(int timeout_ms)
{
    (void)ulTaskNotifyTake(pdTRUE, 0);   /* drop stale finish notifications from earlier rounds */
    int64_t deadline = book_now_ms() + timeout_ms;
    while (!_b.stop_req) {
        if (!drv_us673_is_playing()) {
            return false;
        }
        int64_t left = deadline - book_now_ms();
        if (left <= 0) {
            break;
        }
        uint32_t wait_ms = (left > BOOK_WAIT_RECHECK_MS) ? BOOK_WAIT_RECHECK_MS : (uint32_t)left;
        TickType_t ticks = pdMS_TO_TICKS(wait_ms);
        (void)ulTaskNotifyTake(pdTRUE, ticks > 0 ? ticks : 1);
    }
    return _b.stop_req;
}

static void book_task(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(_b.start_sem, portMAX_DELAY);

        /* ── cycle-start: atomically pick up one play request inside _b.lock ──
           start_sem only means "maybe work"; the real test is pending. In one
           lock: (1) proceed only if pending; (2) consume it + clear stop_req/
           stop_by_wake; (3) pre-set state=WAIT_TTS (not IDLE) so a later on_wake/
           stop sees "in progress" and sets stop_req; (4) strdup params so a
           concurrent set_params can't free them (UAF). */
        char *url = NULL, *id = NULL, *cid = NULL;
        bool inc_tts = true, go;
        uint32_t tts_base_seq = 0;
        long start_off = 0;
        xSemaphoreTake(_b.lock, portMAX_DELAY);
        go = _b.pending;
        if (go) {
            _b.pending      = false;
            _b.stop_req     = false;
            _b.stop_by_wake = false;
            _b.state        = BOOK_WAIT_TTS;
            start_off       = _b.start_off;
            _b.start_off    = 0;
            _b.dl_pos       = 0;
            _b.dl_paused    = false;
            url = book_strdup(_b.url);
            id  = book_strdup(_b.id);
            cid = book_strdup(_b.chapter_id);
            inc_tts = _b.include_tts;
            tts_base_seq = _b.pending_tts_base_seq;
        }
        xSemaphoreGive(_b.lock);

        if (!go) {
            continue;   /* pending cancelled by stop/wake: empty trigger */
        }

        joyinside_log_info(TAG, "cycle start: id=%s cid=%s off=%ld inc_tts=%d", id, cid, start_off, inc_tts);

        if (!url || !id || !cid) {
            app_mem_free(url);
            app_mem_free(id);
            app_mem_free(cid);
            joyinside_log_err(TAG, "cycle start OOM/params, skip");
            xSemaphoreTake(_b.lock, portMAX_DELAY);
            _b.state = BOOK_IDLE;
            xSemaphoreGive(_b.lock);
            continue;
        }

        /* Keepalive safety net: re-arm unconditionally at cycle start. The prior
           cycle's cb may have stopped re-arming after IDLE/stop_req (chapter switch),
           leaving the new chapter without keepalive -> server timeout. */
        book_ping_rearm();

        /* 1) Wait for the lead-in TTS / residual audio to play out before
              streaming the body (single player can't run in parallel). Gate keys
              on THIS round's WS TTS sequence, not is_playing(): a residual from
              the previous round would otherwise satisfy the gate and race the
              real lead-in TTS on the single channel. No TTS frame in the grace
              window -> treat includeTTS as advisory, start the body. */
        if (inc_tts) {
            bool tts_seen = book_wait_tts_audio(tts_base_seq, BOOK_TTS_WAIT_START_MS);
            if (!tts_seen && !_b.stop_req && !drv_us673_is_playing()) {
                joyinside_log_warn(TAG, "includeTTS set but no lead-in TTS audio arrived, start body");
            }
        }
        book_wait_inactive(BOOK_TTS_WAIT_END_MS);        /* wait for it to finish */

        /* ── establish: atomically "re-check abort + commit STREAMING" in the lock
              — closes the "checked stop_req, then woken before EXIT_WAKE_UP" gap.
              A sub-us window remains between unlock and the first UART write; a
              wake there mis-sends EXIT_WAKE_UP+set_book, self-heals via the 15s
              chat timeout (lesson #12). */
        bool aborted_early;
        xSemaphoreTake(_b.lock, portMAX_DELAY);
        aborted_early = _b.stop_req;
        if (!aborted_early) {
            _b.state = BOOK_STREAMING;
        }
        xSemaphoreGive(_b.lock);

        if (aborted_early) {   /* woken/stopped before the body: channel still TTS/new session, don't touch it */
            _b.start_ms = book_now_ms();
            book_send_stop(id, cid, false);
            goto cycle_end;
        }

        /* 2) Uplink open event + HTTP stream the body to US673. */
        _b.start_ms = book_now_ms();
        /* Stop US673 recording at the source (lesson #6): else it uploads the
           book's own audio as "speech" (pollutes ASR + steals WS bandwidth ->
           WS write timeout). hd_block alone is unreliable (TTS tail clears it /
           ignored full-duplex); single-turn belt only. */
        drv_us673_uplink_block_begin();
        drv_us673_mic_stop();
        drv_us673_set_book(true);   /* mark this round audiobook: underrun warnings apply */
        ai_outbound_book_play(id, cid);
        joyinside_log_info(TAG, "streaming: %s", url);

        book_dl_ctx_t dctx = { .pos = start_off, .content_len = -1 };
        int ret = 0, stall = 0, attempts = 0, drops = 0;
        int64_t dl_start = book_now_ms();
        while (!_b.stop_req) {
            long before = dctx.pos;
            attempts++;
            int64_t seg_t0 = book_now_ms();
            joyinside_log_info(TAG, "GET#%d start from=%ld/%d", attempts, before, dctx.content_len);
            ret = book_http_download(url, (dctx.pos == 0) ? 0 : dctx.pos, &dctx);
            int64_t seg_ms = book_now_ms() - seg_t0;
            long seg_bytes = dctx.pos - before;
            int seg_kbps = (seg_ms > 0) ? (int)((long long)seg_bytes * 1000 / 1024 / (long long)seg_ms) : 0;
            joyinside_log_info(TAG, "GET#%d end ret=%d +%ldB in %lldms (%dKB/s) pos=%ld/%d",
                     attempts, ret, seg_bytes, (long long)seg_ms, seg_kbps, dctx.pos, dctx.content_len);
            if (ret == 0 || _b.stop_req) {
                break;   /* segment done / aborted */
            }
            if (dctx.content_len > 0 && dctx.pos >= dctx.content_len) {
                ret = 0;
                break;
            }
            if (_b.dl_paused) {   /* hysteresis pause (not a drop): free the network, wait for LOW then burst */
                _b.dl_paused = false;
                joyinside_log_info(TAG, "buffer full, pause DL; idle until low-water %dKB", BOOK_RING_LOW_WATER / 1024);
                /* No "buffer dropped to LOW" event; polling is the existing
                   pattern. Idle no-drain watchdog: buffer not dropping for
                   BOOK_IDLE_NODRAIN_MS -> warn; for BOOK_IDLE_RECOVER_MS ->
                   hard self-heal (restart the US673 play engine and replay
                   from the head, up to BOOK_RECOVER_MAX times; a legit
                   prompt/insert holds the player only seconds — 60 s without
                   ANY drain means the chip's decoder is jammed). */
                long idle_ref = drv_us673_pending_bytes();
                int64_t idle_ms = book_now_ms();   /* last real drain time (progress only) */
                int64_t last_warn = 0;             /* 15s warn throttle */
                int64_t last_plog = 0;
                int recovers = 0;
                while (!_b.stop_req && drv_us673_pending_bytes() > BOOK_RING_LOW_WATER) {
                    long p = drv_us673_pending_bytes();
                    int64_t now = book_now_ms();
                    if (p < idle_ref) {
                        idle_ref = p;
                        idle_ms = now;
                    }
                    if (now - last_warn >= BOOK_IDLE_NODRAIN_MS && now - idle_ms >= BOOK_IDLE_NODRAIN_MS) {
                        joyinside_log_warn(TAG, "idle no-drain %lldms (buf ~%ldKB held: US673 stalled or prompt busy), keep waiting",
                                 (long long)(now - idle_ms), (long)(p / 1024));
                        last_warn = now;
                    }
                    /* Hard self-heal. Replay from the head, not from the
                       exact breakpoint: the stall often lands INSIDE the
                       ID3v2 tag, so an exact resume would re-feed tag
                       residue; the tag is a few KB, re-downloading it is
                       free and the driver re-skips it (book_lead_feed). */
                    if (recovers < BOOK_RECOVER_MAX && now - idle_ms >= BOOK_IDLE_RECOVER_MS) {
                        recovers++;
                        joyinside_log_warn(TAG, "idle no-drain %lldms, self-heal #%d: restart US673 & replay from head",
                                 (long long)(now - idle_ms), recovers);
                        if (drv_us673_book_recover()) {
                            dctx.pos = 0;      /* replay from head */
                            idle_ms = now;     /* reset no-drain timer for the replay */
                            last_warn = now;
                            last_plog = 0;
                            break;             /* idle loop -> outer loop re-GETs from 0 */
                        }
                        joyinside_log_err(TAG, "book recover failed (%d/%d): US673 unresponsive, abort round",
                                 recovers, BOOK_RECOVER_MAX);
                        _b.stop_req = true;
                        break;
                    }
                    if (now - last_plog >= BOOK_DL_LOG_MS) {
                        last_plog = now;
                        long played = dctx.pos - p;
                        if (played < 0) {
                            played = 0;
                        }
                        int pp = (dctx.content_len > 0) ? (int)((long long)played * 100 / dctx.content_len) : -1;
                        joyinside_log_info(TAG, "idle(DL paused) play %d%% (%ldKB) | buf %ldKB -> drain to low %dKB",
                                 pp, played / 1024, (long)(p / 1024), BOOK_RING_LOW_WATER / 1024);
                    }
                    vTaskDelay(pdMS_TO_TICKS(BOOK_POLL_MS));
                }
                continue;   /* dropped to LOW (or stop_req): reopen Range burst / let outer wrap up */
            }
            if (dctx.pos > before) {
                stall = 0;
            } else {
                stall++;
            }
            drops++;
            if (stall >= BOOK_DL_MAX_STALL) {
                joyinside_log_warn(TAG, "resume stalled at %ld/%d, give up (drops=%d)", dctx.pos, dctx.content_len, drops);
                break;
            }
            joyinside_log_warn(TAG, "stream dropped at %ld/%d, resume by Range (drop#%d)", dctx.pos, dctx.content_len, drops);
            vTaskDelay(pdMS_TO_TICKS(BOOK_DL_RESUME_DELAY_MS));
        }
        int64_t dl_ms = book_now_ms() - dl_start;
        int avg_kbps = (dl_ms > 0) ? (int)((long long)dctx.pos * 1000 / 1024 / (long long)dl_ms) : 0;
        joyinside_log_info(TAG, "chapter summary: %ld/%dB attempts=%d drops=%d in %lldms avg=%dKB/s ret=%d aborted=%d",
                 dctx.pos, dctx.content_len, attempts, drops, (long long)dl_ms, avg_kbps, ret, _b.stop_req);

        if (_b.stop_req) {
            joyinside_log_info(TAG, "aborted (by_wake=%d)", _b.stop_by_wake);
            /* Distinguish abort source, else a late-returning stream would emit
               END/reset onto a channel already taken over by a new session:
                - wake abort: wake handler owns the channel; NEVER reset/END.
                - cloud stop: channel still ours; self-clear + END or play jams. */
            if (!_b.stop_by_wake) {
                drv_us673_play_reset();
                drv_us673_play_end();
                book_send_stop(id, cid, false);
            }
            /* Wake abort: do NOT report AUDIO_BOOK_STOP — let the agent decide the
               next step from the user's speech intent (stop / chat / next). */
        } else if (ret != 0) {
            /* Resume retries still failed (real drop / no Range / bad URL): clean
               hard-stop, do not drain a failed stream — US673 likely underran and
               restarted its decoder; feeding misaligned residue plays as noise. */
            joyinside_log_warn(TAG, "http download ret=%d, hard-stop US673 (not-finished)", ret);
            drv_us673_play_reset();
            drv_us673_play_end();
            book_send_stop(id, cid, false);
        } else if (dctx.pos == 0) {
            /* Zero-byte completion (empty URL / CL:0 / 200 no body): MUST NOT
               report finished, or the server advances to the next chapter =
               skip (lesson #11). Never fed data, so play is not CLOUD: no reset/END. */
            joyinside_log_warn(TAG, "zero-byte download (empty/invalid URL), report not-finished");
            book_send_stop(id, cid, false);
        } else {
            /* Natural EOF: mark all data queued and let US673 drain the ring via
               GET before it emits END. NOT play_end() — that IDLEs immediately
               and permanently truncates the ring tail buffered at EOF (lesson #2). */
            joyinside_log_info(TAG, "download EOF, draining US673");
            drv_us673_reply_all_sent();
            book_wait_inactive(BOOK_DRAIN_WAIT_MS);
            if (_b.stop_by_wake) {
                /* Woken during drain: same as abort, channel taken over, never
                   report STOP (deep buffer + burst make the drain window long, so
                   wake lands here easily; must match the abort wake guard). */
            } else {
                /* finish is judged on real drain: book_wait_until can't tell drain
                   from timeout, so query is_playing directly — still playing means
                   US673 jammed, report finish=false to avoid a server skip. */
                bool drained = !drv_us673_is_playing();
                book_send_stop(id, cid, drained && !_b.stop_req);
            }
        }

cycle_end:
        drv_us673_set_book(false);   /* leave book mode: normal cloud-TTS gaps no longer warn underrun */
        xSemaphoreTake(_b.lock, portMAX_DELAY);
        _b.state = BOOK_IDLE;         /* settle inside the lock; ping cb sees IDLE next and stops */
        xSemaphoreGive(_b.lock);
        joyinside_log_info(TAG, "cycle end: back to IDLE (id=%s cid=%s)", id, cid);
        app_mem_free(url);
        app_mem_free(id);
        app_mem_free(cid);
    }
}

/* Re-arm the keepalive (one-shot esp_timer, re-armed after each send). Safe from
   any context (esp_timer stop/start_once are internally locked); "send then
   re-arm" keeps the next ping after the previous WS write returns, never stacked. */
static void book_ping_rearm(void)
{
    esp_timer_stop(_b.ping_timer);   /* idempotent: error when not running, ignored */
    esp_timer_start_once(_b.ping_timer, (uint64_t)BOOK_PING_INTERVAL_MS * 1000);
}

/* esp_timer callback (runs on the shared esp_timer task): MUST be short and
   non-blocking — only gives ping_sem; never do the blocking WS write here. */
static void book_ping_timer_cb(void *arg)
{
    (void)arg;
    if (_b.ping_sem) {
        xSemaphoreGive(_b.ping_sem);
    }
}

/* Keepalive worker: woken by the esp_timer callback, does one uplink ping and
   refreshes the silence window, then re-arms. Carried on a dedicated task (not
   the esp_timer callback) because the WS write can block ~6s (lesson #15). */
static void book_ping_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (xSemaphoreTake(_b.ping_sem, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        /* Stop conditions: book truly finished (IDLE, no pending) or truly
           aborted (stop_req, no pending). A chapter switch sets stop_req+pending
           together — must NOT stop then (>2s gap would let the server close), so
           only !pending really stops (lesson #4). */
        if ((_b.state == BOOK_IDLE || _b.stop_req) && !_b.pending) {
            joyinside_log_info(TAG, "ping: skip (state=%d stop_req=%d pending=%d) — keepalive stopped",
                     _b.state, _b.stop_req, _b.pending);
            continue;
        }
        esp_err_t pr = ai_outbound_book_ping();
        if (pr == ESP_OK) {
            _b.ping_fail = 0;
            ai_chat_timer_tick();   /* only refresh when the ping really went out (else a dead session is kept alive) */
            book_ping_rearm();      /* schedule the next 1s keepalive; don't fall through to the failure path */
            continue;
        } else if (!ai_reconnect_is_pending() && !ai_ws_client_is_active() &&
                   ++_b.ping_fail >= BOOK_PING_FAIL_MAX) {
            /* Repeated WS write failures = session dead: stop the book and stop
               re-arming. Don't self-terminate while the link may still recover
               (lesson #4): "recovering" spans two phases — ai_reconnect_is_pending()
               covers the backoff wait, ai_ws_client_is_active() covers the
               in-flight connect + established window. Fate decided by reconnect. */
            joyinside_log_warn(TAG, "ping failed x%d, WS session dead -> stop book", _b.ping_fail);
            _b.stop_req = true;
            book_wake_waiter();
            continue;   /* don't re-arm; keepalive stops */
        }
        joyinside_log_warn(TAG, "ping failed (pr=%d, fail=%d, reconnecting=%d active=%d) — re-arm and retry",
                 pr, _b.ping_fail, ai_reconnect_is_pending(), ai_ws_client_is_active());
        book_ping_rearm();   /* success / transient / reconnecting: fire again in 1s */
    }
}

/* Lazy init (resources created on first play). set_params and play are both
   called from the WS task in order, no concurrency, so this is safe. */
static int book_lazy_init(void)
{
    if (_b.inited) {
        return 0;
    }
    _b.lock      = xSemaphoreCreateMutex();
    _b.start_sem = xSemaphoreCreateBinary();
    _b.ping_sem  = xSemaphoreCreateBinary();
    esp_timer_create_args_t ping_args = { .callback = book_ping_timer_cb, .name = "book_ping" };
    if (!_b.lock || !_b.start_sem || !_b.ping_sem ||
        esp_timer_create(&ping_args, &_b.ping_timer) != ESP_OK) {
        joyinside_log_err(TAG, "lazy init failed");
        return -1;
    }
    /* Book task at prio BOOK(4), below WS_CLIENT(5): its TLS decrypt + feed must
       not starve the WS ping/pong (lesson #5). The ring + backpressure cover the
       CPU it yields. Stack in PSRAM. */
    const app_task_spec_t book_spec = {
        .name        = "book",
        .fn          = book_task,
        .stack_bytes = APP_TASK_STACK_BOOK,
        .priority    = APP_TASK_PRIO_BOOK,
        .core_id     = APP_TASK_CORE_ANY,
        .caps        = MALLOC_CAP_SPIRAM,
    };
    if (app_task_create(&book_spec, NULL, &_b.task) != ESP_OK || !_b.task) {
        joyinside_log_err(TAG, "create task failed");
        return -1;
    }
    /* Keepalive worker carries the blocking WS write. Prio BOOK_PING(5), above the
       downloader(4), so the ping is not starved by the pull. */
    const app_task_spec_t ping_spec = {
        .name        = "book_ping",
        .fn          = book_ping_task,
        .stack_bytes = APP_TASK_STACK_BOOK_PING,
        .priority    = APP_TASK_PRIO_BOOK_PING,
        .core_id     = APP_TASK_CORE_ANY,
        .caps        = MALLOC_CAP_SPIRAM,
    };
    if (app_task_create(&ping_spec, NULL, NULL) != ESP_OK) {
        joyinside_log_err(TAG, "create ping task failed");
        return -1;
    }
    _b.inited = true;
    joyinside_log_info(TAG, "lazy init OK: book+ping tasks + ping timer ready");
    return 0;
}

/* ---- Public interface ---- */

esp_err_t ai_book_set_params(const char *id, const char *chapter_id,
                             const char *audio_url, bool include_tts)
{
    if (!id || !chapter_id || !audio_url) {
        joyinside_log_err(TAG, "set_params: id/chapter_id/audio_url required");
        return ESP_ERR_INVALID_ARG;
    }
    if (book_lazy_init() != 0) {
        return ESP_FAIL;
    }

    xSemaphoreTake(_b.lock, portMAX_DELAY);
    app_mem_free(_b.id);
    app_mem_free(_b.chapter_id);
    app_mem_free(_b.url);
    _b.id          = book_strdup(id);
    _b.chapter_id  = book_strdup(chapter_id);
    _b.url         = book_strdup(audio_url);
    _b.include_tts = include_tts;
    xSemaphoreGive(_b.lock);
    return ESP_OK;
}

/* Clear the resume context (a new book / explicit stop supersedes it). Must be
   called inside _b.lock. */
static void book_resume_ctx_clear_locked(void)
{
    if (!_b.resume_pending && !_b.resume_url && !_b.resume_id && !_b.resume_cid) {
        return;
    }
    app_mem_free(_b.resume_url);
    app_mem_free(_b.resume_id);
    app_mem_free(_b.resume_cid);
    _b.resume_url = _b.resume_id = _b.resume_cid = NULL;
    _b.resume_pending = false;
}

esp_err_t ai_book_play(void)
{
    if (book_lazy_init() != 0) {
        return ESP_FAIL;
    }
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    if (_b.pending) {   /* fast chapter switch: the later one supersedes */
        joyinside_log_warn(TAG, "new play supersedes a not-yet-started chapter");
    }
    book_resume_ctx_clear_locked();   /* explicit new chapter -> void any pending resume */
    _b.pending = true;
    _b.pending_tts_base_seq = _b.tts_audio_seq;
    if (_b.state != BOOK_IDLE) {   /* still playing the previous chapter: ask it to wrap up */
        _b.stop_req = true;
        book_wake_waiter();
    }
    xSemaphoreGive(_b.lock);

    _b.ping_fail = 0;
    book_ping_rearm();
    xSemaphoreGive(_b.start_sem);
    joyinside_log_info(TAG, "play: armed + ping re-armed");
    return ESP_OK;
}

/* Halt an in-flight chapter: cancel a not-yet-started pending chapter and abort
   any active download (book_task sees stop_req, wraps up next chunk). clear_resume
   =true voids a pending wake-armed resume (explicit stop = "don't come back");
   false leaves it for the session teardown funnel to resume after the round.
   Inside _b.lock. Does NOT touch stop_by_wake (see ai_book_stop). */
static void book_halt_locked(bool clear_resume)
{
    _b.pending = false;   /* cancel a not-yet-started chapter: "PLAY(B) then STOP still plays B" */
    if (clear_resume) {
        book_resume_ctx_clear_locked();   /* explicit stop -> void any pending resume */
    }
    if (_b.state != BOOK_IDLE) {
        /* Don't touch stop_by_wake: it's the "channel taken over by wake" latch,
           cleared only by book_task at cycle start. Writing false here would
           erase an earlier wake source -> abort resets+ENDs a channel already
           taken by a new session, truncating the reply (lesson #1). */
        _b.stop_req = true;
        book_wake_waiter();
    }
}

esp_err_t ai_book_stop(void)
{
    if (!_b.inited) {
        return ESP_OK;
    }
    book_state_t st;
    bool pending_v, stop_req_v;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    book_halt_locked(true);   /* explicit stop: abort + void resume */
    st = _b.state; pending_v = _b.pending; stop_req_v = _b.stop_req;
    xSemaphoreGive(_b.lock);
    joyinside_log_info(TAG, "stop: state=%d pending=%d stop_req=%d", st, pending_v, stop_req_v);
    return ESP_OK;
}

esp_err_t ai_book_abort(void)
{
    if (!_b.inited) {
        return ESP_OK;
    }
    book_state_t st;
    bool pending_v, stop_req_v;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    book_halt_locked(false);   /* session teardown: abort but keep resume context */
    st = _b.state; pending_v = _b.pending; stop_req_v = _b.stop_req;
    xSemaphoreGive(_b.lock);
    joyinside_log_info(TAG, "abort: state=%d pending=%d stop_req=%d", st, pending_v, stop_req_v);
    return ESP_OK;
}

bool ai_book_has_resume_pending(void)
{
    if (!_b.inited) {
        return false;
    }
    bool v;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    v = _b.resume_pending;
    xSemaphoreGive(_b.lock);
    return v;
}

void ai_book_on_tts_audio(void)
{
    if (_b.inited) {
        _b.tts_audio_seq++;
        if (_b.state == BOOK_WAIT_TTS) {
            book_wake_waiter();
        }
    }
}

void ai_book_on_reply_finished(void)
{
    if (_b.inited && _b.state != BOOK_IDLE) {
        book_wake_waiter();
    }
}

void ai_book_on_wake(void)
{
    if (!_b.inited) {
        return;
    }
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    _b.pending = false;   /* cancel a not-yet-started chapter: channel goes to the new session */
    if (_b.state != BOOK_IDLE) {
        /* Set stop_by_wake BEFORE stop_req so any observer that sees stop_req also
           sees stop_by_wake -> the abort branch never resets/ENDs a taken channel. */
        _b.stop_by_wake = true;
        _b.stop_req = true;
        book_wake_waiter();
        /* Snapshot the resume context for a post-dialog resume. Breakpoint = the
           real playout position, computed now as dl_pos - pending (lesson #19):
           after EOF recv_cb has stopped and US673 is still draining, so only a
           live compute is accurate. MUST run before the ring is reset. */
        app_mem_free(_b.resume_url);
        app_mem_free(_b.resume_id);
        app_mem_free(_b.resume_cid);
        _b.resume_url = book_strdup(_b.url);
        _b.resume_id  = book_strdup(_b.id);
        _b.resume_cid = book_strdup(_b.chapter_id);
        long pp = _b.dl_pos - drv_us673_pending_bytes();
        _b.resume_off = (pp > 0) ? pp : 0;
        _b.resume_pending = (_b.resume_url && _b.resume_id && _b.resume_cid);
        joyinside_log_info(TAG, "on_wake: abort active book, resume armed off=%ld (state=%d)", _b.resume_off, _b.state);
    } else {
        joyinside_log_info(TAG, "on_wake: no active book (state=IDLE)");
    }
    xSemaphoreGive(_b.lock);
}

esp_err_t ai_book_resume(void)
{
    if (!_b.inited) {
        return ESP_OK;
    }
    long off = 0;
    int trig = 0;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    if (_b.resume_pending && _b.resume_url && _b.resume_id && _b.resume_cid) {
        app_mem_free(_b.url);
        app_mem_free(_b.id);
        app_mem_free(_b.chapter_id);
        _b.url = _b.resume_url;   /* hand over ownership, no re-copy */
        _b.id = _b.resume_id;
        _b.chapter_id = _b.resume_cid;
        _b.resume_url = _b.resume_id = _b.resume_cid = NULL;
        _b.start_off   = _b.resume_off;   /* cycle-start uses this -> first GET Range-resumes from the breakpoint */
        _b.include_tts = false;           /* local resume has no server lead-in TTS */
        _b.pending     = true;
        _b.pending_tts_base_seq = _b.tts_audio_seq;
        if (_b.state != BOOK_IDLE) {
            _b.stop_req = true;   /* belt: usually already IDLE after a wake */
            book_wake_waiter();
        }
        _b.resume_pending = false;
        off = _b.start_off;
        trig = 1;
    }
    xSemaphoreGive(_b.lock);
    if (trig) {
        _b.ping_fail = 0;
        book_ping_rearm();
        xSemaphoreGive(_b.start_sem);
        joyinside_log_info(TAG, "resume from off=%ld", off);
    }
    return ESP_OK;
}
