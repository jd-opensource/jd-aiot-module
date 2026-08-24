/*
 * Audiobook playback controller. Streams chapter MP3 over HTTPS and feeds it to
 * the US673 play channel; keepalive ping on a private timer/worker task.
 */

#include "ai_book.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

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

/* 云端保活。协议要求间隔不超过 2 秒。 */
#define BOOK_PING_INTERVAL_MS       1000
#define BOOK_PING_FAIL_MAX          3

/* 下载突发滞回：缓冲达到高水位时断开 HTTP，降到低水位后用 Range 续传。 */
#define BOOK_RING_LOW_WATER         (512 * 1024)
#define BOOK_DL_RESUME_DELAY_MS     300
#define BOOK_DL_MAX_STALL           3

/* 近空缓冲且 4 秒内下载不足 16KB 时，判定连接卡住并触发 Range 重连。 */
#define BOOK_DL_STALL_ABORT_MS      4000
#define BOOK_DL_STALL_PROGRESS_MIN  (16 * 1024)
#define BOOK_DL_STALL_LOW_WATER     (16 * 1024)

/* 前导 TTS 与播放收尾等待。 */
#define BOOK_TTS_WAIT_START_MS      5000
#define BOOK_TTS_WAIT_END_MS        60000
#define BOOK_DRAIN_WAIT_MS          ((DRV_US673_PLAY_RING_BYTES / 8192) * 1000 + 20000)
#define BOOK_WAIT_RECHECK_MS        500

/* 高水位空闲期的无消耗检测与自恢复。 */
#define BOOK_POLL_MS                100
#define BOOK_IDLE_NODRAIN_MS        15000
#define BOOK_IDLE_RECOVER_MS        60000
#define BOOK_RECOVER_MAX            2

/* HTTPS 单次读取大小，以及正常起播需要预存的可播放时长。 */
#define BOOK_DL_READ_BUF            8192
#define BOOK_PREBUFFER_SECONDS      10

typedef enum {
    BOOK_IDLE = 0,
    BOOK_WAIT_TTS,     /* waiting for the lead-in TTS / residual audio to play out */
    BOOK_STREAMING,    /* HTTP-streaming the chapter body */
} book_state_t;

/* ── Play control state machine ──
 * state/pending/stop_req/stop_by_wake guarded by _b.lock. Exceptions: book task
 * hot path reads them volatile/unlocked; ping worker sets stop_req lock-free. */
static struct {
    char *id;
    char *chapter_id;
    char *url;
    bool  include_tts;
    int   duration_s;                /* cloud totalLength; converts 10s of playable MP3 to bytes */

    volatile book_state_t state;   /* migrations written inside _b.lock; hot path/ping read only */
    bool pending;                  /* new chapter queued, book task not yet picked it up */
    volatile bool stop_req;        /* abort the current playback (wake / cloud stop / chapter switch) */
    volatile bool stop_by_wake;    /* abort was wake-triggered (channel already taken over — latch) */
    volatile bool restart_req;     /* US673 restarted; book task must recover from the head */
    int  ping_fail;                /* consecutive keepalive send failures */
    int64_t start_ms;              /* body playback start time (for progress) */

    /* Keepalive: one-shot esp_timer; callback only posts ping_sem to book_ping_task. */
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
    int  start_content_len;        /* total bytes restored with start_off for a resume cycle */
    volatile long dl_pos;          /* cumulative download position; recv_cb single-writer, on_wake reads only */
    volatile long content_len;     /* chapter total bytes (known after first GET headers); for STOP progress */
    bool  dl_paused;               /* hysteresis burst pause; book-task-only, no lock */
    bool  resume_pending;          /* wake-abort left a resume pending (the 3 strings + metadata guarded by _b.lock) */
    char *resume_url;
    char *resume_id;
    char *resume_cid;
    long  resume_off;
    int   resume_content_len;
    int   resume_duration_s;
} _b;

static void book_ping_rearm(void);

static inline int64_t book_now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static int book_prebuffer_bytes(int content_len, int duration_s)
{
    if (content_len <= 0 || duration_s <= 0) {
        return DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES;
    }
    int64_t bytes = ((int64_t)content_len * BOOK_PREBUFFER_SECONDS + duration_s - 1) / duration_s;
    if (bytes < DRV_US673_FEED_MAX_LEN * 2) {
        bytes = DRV_US673_FEED_MAX_LEN * 2;
    } else if (bytes > DRV_US673_PLAY_RING_HIGH_WATER_BYTES) {
        bytes = DRV_US673_PLAY_RING_HIGH_WATER_BYTES;
    }
    return (int)bytes;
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

static bool book_force_end_owned(void)
{
    for (int attempt = 0; attempt < 3; attempt++) {
        if (drv_us673_book_force_end() || !drv_us673_book_owns_player()) {
            return true;
        }
    }
    joyinside_log_err(TAG, "book force-end could not queue END after retries");
    return false;
}

/* Snapshot the absolute played-byte position before any ring reset or owner change. */
static long book_played_bytes_snapshot(void)
{
    if (_b.stop_by_wake) {
        return _b.resume_off;   /* zero is a valid wake breakpoint */
    }
    long played = _b.dl_pos - drv_us673_pending_bytes();
    return played > 0 ? played : 0;
}

/* ---- Uplink stop report: compute progress from immutable cycle metadata ---- */
static void book_send_stop(const char *id, const char *cid, int duration_s,
                           int content_len, long played, bool finish)
{
    int progress;
    if (duration_s > 0 && content_len > 0) {
        if (played < 0) {
            played = 0;
        } else if (played > content_len) {
            played = content_len;
        }
        progress = (int)((long long)played * duration_s / content_len);
    } else {
        progress = (int)((book_now_ms() - _b.start_ms) / 1000);
        if (progress < 0) {
            progress = 0;
        }
    }
    joyinside_log_info(TAG, "send STOP: id=%s cid=%s progress=%ds finish=%d (wake=%d)",
             id, cid, progress, finish, _b.stop_by_wake);
    ai_outbound_book_stop(id, cid, progress, finish);
    /* Arm a one-shot mic-open after the reply plays out; skipped on wake-abort
       (US673 is already recording from KWS). */
    if (!_b.stop_by_wake) {
        drv_us673_arm_book_followup();
    }
}

typedef struct {
    char content_range[96];
} book_http_response_t;

static esp_err_t book_http_event(esp_http_client_event_t *evt)
{
    if (evt && evt->event_id == HTTP_EVENT_ON_HEADER && evt->user_data &&
        evt->header_key && evt->header_value &&
        strcasecmp(evt->header_key, "Content-Range") == 0) {
        book_http_response_t *response = (book_http_response_t *)evt->user_data;
        snprintf(response->content_range, sizeof(response->content_range),
                 "%s", evt->header_value);
    }
    return ESP_OK;
}

typedef struct {
    long pos;
    int content_len;
    int duration_s;
    int last_play_pct;
} book_dl_ctx_t;

static bool book_play_progress_changed(book_dl_ctx_t *dctx, long pending,
                                       int *play_pct, long *played)
{
    if (!dctx || dctx->content_len <= 0) {
        return false;
    }
    long done = dctx->pos - pending;
    if (done < 0) {
        done = 0;
    } else if (done > dctx->content_len) {
        done = dctx->content_len;
    }
    int pct = (int)((long long)done * 100 / dctx->content_len);
    if (pct < dctx->last_play_pct) {
        pct = dctx->last_play_pct;   /* 缓冲重填瞬间 pending 突增使净值回跳:只进不退 */
    }
    if (pct == dctx->last_play_pct) {
        return false;
    }
    dctx->last_play_pct = pct;
    if (play_pct) {
        *play_pct = pct;
    }
    if (played) {
        *played = done;
    }
    return true;
}

static bool book_recover_restart(book_dl_ctx_t *dctx, int *recovers)
{
    bool driver_pending = drv_us673_book_restart_pending();
    bool pending = _b.restart_req || driver_pending;
    if (!pending) {
        return false;
    }
    _b.restart_req = false;
    if (!drv_us673_book_owns_player()) {
        joyinside_log_info(TAG, "US673 restart preceded book player ownership; start body fresh");
        return false;
    }
    if (*recovers >= BOOK_RECOVER_MAX) {
        joyinside_log_err(TAG, "US673 restart recovery exhausted (%d/%d)",
                          *recovers, BOOK_RECOVER_MAX);
        _b.stop_req = true;
        return false;
    }
    (*recovers)++;
    joyinside_log_warn(TAG, "US673 restarted, self-heal #%d: restart player & replay from head",
                       *recovers);
    dctx->pos = 0;
    dctx->last_play_pct = -1;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    _b.dl_pos = 0;
    xSemaphoreGive(_b.lock);
    if (!drv_us673_book_recover()) {
        joyinside_log_err(TAG, "US673 restart recovery failed (%d/%d)",
                          *recovers, BOOK_RECOVER_MAX);
        _b.stop_req = true;
        return false;
    }
    return true;
}

/* One download-health line whenever integer playback progress changes. */
static void book_dl_health_log(book_dl_ctx_t *dctx)
{
    static int64_t last_ms = 0;
    static long    last_pos = 0;
    static int     last_used = -1;
    int64_t now = book_now_ms();
    int used = drv_us673_pending_bytes();
    int play_prog;
    if (!book_play_progress_changed(dctx, used, &play_prog, NULL)) {
        return;
    }

    int64_t dt = now - last_ms;
    long dpos = dctx->pos - last_pos;   /* pos rewind (chapter switch/resume start) -> clamp to 0 */
    if (dpos < 0) {
        dpos = 0;
    }
    int kbps = (last_ms != 0 && dt > 0) ? (int)((long long)dpos * 1000 / 1024 / (long long)dt) : 0;
    const char *trend = (last_used < 0) ? "-" : (used > last_used + 4096 ? "^" : (used < last_used - 4096 ? "v" : "="));
    /* Health by absolute buffer (~playable seconds), not % of the (2 MB) high water. */
    const char *health = (used >= 256 * 1024) ? "ok" : (used >= 96 * 1024 ? "low" : "crit");
    int prog = (int)((long long)dctx->pos * 100 / dctx->content_len);
    wifi_ap_record_t ap = {0};
    int rssi = (esp_wifi_sta_get_ap_info(&ap) == 0) ? ap.rssi : 0;

    last_ms = now;
    last_pos = dctx->pos;
    last_used = used;
    joyinside_log_info(TAG, "dl %d%% play %d%% (%ld/%dKB) | %dKB/s | buf %dKB/%dKB %s%s | %ddBm",
             prog, play_prog, dctx->pos / 1024, dctx->content_len / 1024,
             kbps, used / 1024, DRV_US673_PLAY_RING_HIGH_WATER_BYTES / 1024, trend, health, rssi);
}

/* ---- HTTP stream callback: feed each chunk (<=DRV_US673_FEED_MAX_LEN) to US673,
        with backpressure + abort checks ---- */
static int book_http_recv_cb(book_dl_ctx_t *dctx, unsigned char *buf, int len, int offset, int content_length)
{
    int sent = 0;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    while (sent < len) {
        if (_b.stop_req || _b.restart_req) {
            xSemaphoreGive(_b.lock);
            return -1;   /* wake / stop / US673 restart: abort the stream */
        }
        int chunk = (len - sent) > DRV_US673_FEED_MAX_LEN ? DRV_US673_FEED_MAX_LEN : (len - sent);
        drv_us673_play_feed_book(buf + sent, chunk);   /* lock order: book -> driver */
        sent += chunk;
    }
    if (dctx) {
        dctx->pos = (long)offset + len;   /* offset = cumulative start of this block; Range resumes from it */
        if (dctx->content_len < 0) {
            dctx->content_len = offset + content_length;   /* first block gives the true total */
        }
        _b.dl_pos = dctx->pos;
        _b.content_len = dctx->content_len;
    }
    xSemaphoreGive(_b.lock);
    if (dctx) {
        book_dl_health_log(dctx);

        /* Near-empty buffer + no progress -> abort; outer loop resumes by Range. */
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
    /* Buffer hit HIGH: pause and drop the connection; resume by Range at LOW. */
    if (drv_us673_pending_bytes() >= DRV_US673_PLAY_RING_HIGH_WATER_BYTES) {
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
    book_http_response_t response = {0};
    esp_http_client_config_t cfg = {
        .url               = url,
        .timeout_ms        = 15000,
        .buffer_size       = BOOK_DL_READ_BUF,
        .crt_bundle_attach = esp_crt_bundle_attach,   /* verify https (360buyimg) via IDF cert bundle */
        .keep_alive_enable = false,                   /* one connection per segment */
        .event_handler     = book_http_event,
        .user_data         = &response,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        return -1;
    }

    char *buf = (char *)app_mem_alloc_psram(BOOK_DL_READ_BUF);   /* PSRAM read buf */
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
    /* Resume must get 206; a 200 from the head would misalign -> abort. */
    if (range_start > 0 && status != 206) {
        joyinside_log_warn(TAG, "resume expected 206 but got %d, abort", status);
        goto cleanup;
    }
    if (clen <= 0) {   /* no Content-Length (chunked/unknown): fail */
        joyinside_log_warn(TAG, "no Content-Length (clen=%lld), abort", (long long)clen);
        goto cleanup;
    }
    int64_t response_total = clen;
    if (status == 206) {
        const char *content_range = response.content_range;
        char range_unit[16] = {0};
        long long cr_start = -1, cr_end = -1, cr_total = -1;
        if (content_range[0] == '\0' ||
            sscanf(content_range, "%15s %lld-%lld/%lld", range_unit,
                   &cr_start, &cr_end, &cr_total) != 4 ||
            strcasecmp(range_unit, "bytes") != 0 ||
            cr_start != range_start || cr_end < cr_start ||
            cr_end - cr_start + 1 != clen || cr_total <= cr_end ||
            (dctx && dctx->content_len > 0 && cr_total != dctx->content_len)) {
            joyinside_log_warn(TAG, "invalid Content-Range '%s' (from=%ld len=%lld), abort",
                               content_range ? content_range : "", range_start, (long long)clen);
            goto cleanup;
        }
        response_total = cr_total;
    }
    if (dctx && dctx->content_len < 0) {
        int64_t total = response_total;
        if (total > INT32_MAX) {
            joyinside_log_warn(TAG, "content too large (%lld), abort", (long long)total);
            goto cleanup;
        }
        dctx->content_len = (int)total;
        xSemaphoreTake(_b.lock, portMAX_DELAY);
        _b.content_len = dctx->content_len;
        xSemaphoreGive(_b.lock);
        int target = book_prebuffer_bytes(dctx->content_len, dctx->duration_s);
        drv_us673_set_book_prebuffer_bytes(target);
        joyinside_log_info(TAG, "prebuffer target: %dKB (~%ds audio, total=%dKB/%ds)",
                 target / 1024, BOOK_PREBUFFER_SECONDS,
                 dctx->content_len / 1024, dctx->duration_s);
    }

    long cur = (range_start > 0) ? range_start : 0;
    while (1) {
        if (_b.stop_req || _b.restart_req) {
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
    while (!_b.stop_req && !_b.restart_req && _b.tts_audio_seq == base_seq) {
        int64_t left = deadline - book_now_ms();
        if (left <= 0) {
            break;
        }
        TickType_t ticks = pdMS_TO_TICKS((uint32_t)left);
        (void)ulTaskNotifyTake(pdTRUE, ticks > 0 ? ticks : 1);
    }
    return !_b.stop_req && _b.tts_audio_seq != base_seq;
}

/* Wait until the player is inactive (or timeout/abort); returns whether cut
   short by stop_req. Event-assisted with a bounded recheck fallback. */
static bool book_wait_inactive(int timeout_ms, book_dl_ctx_t *dctx)
{
    (void)ulTaskNotifyTake(pdTRUE, 0);   /* drop stale finish notifications from earlier rounds */
    int64_t deadline = book_now_ms() + timeout_ms;
    while (!_b.stop_req) {
        if (drv_us673_book_restart_pending()) {
            _b.restart_req = true;
        }
        if (_b.restart_req) {
            break;
        }
        if (dctx) {
            long pending = drv_us673_pending_bytes();
            int play_pct;
            long played;
            if (book_play_progress_changed(dctx, pending, &play_pct, &played)) {
                joyinside_log_info(TAG, "draining play %d%% (%ldKB) | buf %ldKB",
                         play_pct, played / 1024, pending / 1024);
            }
        }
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
           Consume pending, clear stop flags, pre-set WAIT_TTS, strdup params
           so a concurrent set_params can't free them. */
        char *url = NULL, *id = NULL, *cid = NULL;
        bool inc_tts = true, go;
        int duration_s = 0;
        int start_content_len = 0;
        uint32_t tts_base_seq = 0;
        long start_off = 0;
        xSemaphoreTake(_b.lock, portMAX_DELAY);
        go = _b.pending;
        if (go) {
            _b.pending      = false;
            _b.stop_req     = false;
            _b.stop_by_wake = false;
            _b.restart_req  = false;
            _b.state        = BOOK_WAIT_TTS;
            start_off       = _b.start_off;
            start_content_len = _b.start_content_len;
            _b.start_off    = 0;
            _b.start_content_len = 0;
            _b.dl_pos       = start_off;
            _b.content_len  = start_content_len;
            _b.dl_paused    = false;
            url = book_strdup(_b.url);
            id  = book_strdup(_b.id);
            cid = book_strdup(_b.chapter_id);
            inc_tts = _b.include_tts;
            duration_s = _b.duration_s;
            tts_base_seq = _b.pending_tts_base_seq;
        }
        xSemaphoreGive(_b.lock);

        if (!go) {
            continue;   /* pending cancelled by stop/wake: empty trigger */
        }

        joyinside_log_info(TAG, "cycle start: id=%s cid=%s off=%ld inc_tts=%d", id, cid, start_off, inc_tts);

        /* 书流接管:取消 book_send_stop 武装的收尾开麦,防切章/重启时
           对话 TTS 播完 0x020D 误开麦 → US673 录音态播放卡死。 */
        drv_us673_clear_book_followup();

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

        /* Re-arm keepalive unconditionally: the prior cycle may have stopped it. */
        book_ping_rearm();

        /* 1) Wait for the lead-in TTS to play out before streaming the body.
           Gate on this round's WS TTS sequence so residual audio from the
           previous round can't satisfy it; absent TTS -> start body anyway. */
        if (inc_tts) {
            bool tts_seen = book_wait_tts_audio(tts_base_seq, BOOK_TTS_WAIT_START_MS);
            if (!tts_seen && !_b.stop_req && !drv_us673_is_playing()) {
                joyinside_log_warn(TAG, "includeTTS set but no lead-in TTS audio arrived, start body");
            }
        }
        book_wait_inactive(BOOK_TTS_WAIT_END_MS, NULL);  /* wait for it to finish */

        /* ── establish: atomically re-check abort + commit STREAMING in the lock ──
           Closes the "checked stop_req, then woken before EXIT_WAKE_UP" gap. */
        bool aborted_early;
        xSemaphoreTake(_b.lock, portMAX_DELAY);
        aborted_early = _b.stop_req || drv_us673_wake_pending();
        if (!aborted_early) {
            _b.state = BOOK_STREAMING;
            _b.start_ms = book_now_ms();
            drv_us673_uplink_block_begin();
            drv_us673_mic_stop();
            drv_us673_set_book(true);
        }
        xSemaphoreGive(_b.lock);

        if (aborted_early) {   /* woken/stopped before the body: channel still TTS/new session, don't touch it */
            _b.start_ms = book_now_ms();
            book_send_stop(id, cid, duration_s, (int)_b.content_len,
                           book_played_bytes_snapshot(), false);
            goto cycle_end;
        }

        /* 2) Uplink open event + HTTP stream the body to US673. */
        ai_outbound_book_play(id, cid);
        joyinside_log_info(TAG, "streaming: %s", url);

        book_dl_ctx_t dctx = {
            .pos = start_off,
            .content_len = start_content_len > 0 ? start_content_len : -1,
            .duration_s = duration_s,
            .last_play_pct = -1,
        };
        if (dctx.content_len > 0) {
            drv_us673_set_book_prebuffer_bytes(book_prebuffer_bytes(dctx.content_len, duration_s));
        }
        int ret = 0, stall = 0, attempts = 0, drops = 0, recovers = 0;
        int64_t dl_start = book_now_ms();
stream_again:
        while (!_b.stop_req) {
            if (book_recover_restart(&dctx, &recovers)) {
                stall = 0;
            }
            if (_b.stop_req) {
                break;
            }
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
            if (book_recover_restart(&dctx, &recovers)) {
                stall = 0;
                continue;
            }
            if (_b.stop_req) {
                break;
            }
            if (ret == 0) {
                if (dctx.content_len > 0 && dctx.pos < dctx.content_len) {
                    joyinside_log_info(TAG, "partial segment complete at %ld/%d, continue Range",
                                       dctx.pos, dctx.content_len);
                    stall = 0;
                    continue;
                }
                break;
            }
            if (dctx.content_len > 0 && dctx.pos >= dctx.content_len) {
                ret = 0;
                break;
            }
            if (_b.dl_paused) {   /* hysteresis pause (not a drop): free the network, wait for LOW then burst */
                _b.dl_paused = false;
                joyinside_log_info(TAG, "buffer full, pause DL; idle until low-water %dKB", BOOK_RING_LOW_WATER / 1024);
                /* Idle no-drain watchdog: warn after BOOK_IDLE_NODRAIN_MS, then
                   self-heal (restart US673 + replay from head) after
                   BOOK_IDLE_RECOVER_MS, up to BOOK_RECOVER_MAX times. */
                long idle_ref = drv_us673_pending_bytes();
                int64_t idle_ms = book_now_ms();   /* last real drain time (progress only) */
                int64_t last_warn = 0;             /* 15s warn throttle */
                while (!_b.stop_req && drv_us673_pending_bytes() > BOOK_RING_LOW_WATER) {
                    long p = drv_us673_pending_bytes();
                    int64_t now = book_now_ms();
                    if (book_recover_restart(&dctx, &recovers)) {
                        idle_ms = now;
                        last_warn = now;
                        break;
                    }
                    if (p < idle_ref) {
                        idle_ref = p;
                        idle_ms = now;
                    }
                    if (now - last_warn >= BOOK_IDLE_NODRAIN_MS && now - idle_ms >= BOOK_IDLE_NODRAIN_MS) {
                        joyinside_log_warn(TAG, "idle no-drain %lldms (buf ~%ldKB held: US673 stalled or prompt busy), keep waiting",
                                 (long long)(now - idle_ms), (long)(p / 1024));
                        last_warn = now;
                    }
                    /* Replay from the head: the stall often lands inside the
                       ID3v2 tag, so an exact resume would re-feed tag residue. */
                    if (recovers < BOOK_RECOVER_MAX && now - idle_ms >= BOOK_IDLE_RECOVER_MS) {
                        recovers++;
                        joyinside_log_warn(TAG, "idle no-drain %lldms, self-heal #%d: restart US673 & replay from head",
                                 (long long)(now - idle_ms), recovers);
                        if (drv_us673_book_recover()) {
                            dctx.pos = 0;      /* replay from head */
                            dctx.last_play_pct = -1;
                            _b.dl_pos = 0;
                            idle_ms = now;     /* reset no-drain timer for the replay */
                            last_warn = now;
                            break;             /* idle loop -> outer loop re-GETs from 0 */
                        }
                        joyinside_log_err(TAG, "book recover failed (%d/%d): US673 unresponsive, abort round",
                                 recovers, BOOK_RECOVER_MAX);
                        _b.stop_req = true;
                        break;
                    }
                    int play_pct;
                    long played;
                    if (book_play_progress_changed(&dctx, p, &play_pct, &played)) {
                        joyinside_log_info(TAG, "idle(DL paused) play %d%% (%ldKB) | buf %ldKB -> drain to low %dKB",
                                 play_pct, played / 1024, p / 1024, BOOK_RING_LOW_WATER / 1024);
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
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(BOOK_DL_RESUME_DELAY_MS));
        }
        int64_t dl_ms = book_now_ms() - dl_start;
        int avg_kbps = (dl_ms > 0) ? (int)((long long)dctx.pos * 1000 / 1024 / (long long)dl_ms) : 0;
        joyinside_log_info(TAG, "chapter summary: %ld/%dB attempts=%d drops=%d in %lldms avg=%dKB/s ret=%d aborted=%d",
                 dctx.pos, dctx.content_len, attempts, drops, (long long)dl_ms, avg_kbps, ret, _b.stop_req);

        int stop_content_len = dctx.content_len > 0 ? dctx.content_len : (int)_b.content_len;
        if (_b.stop_req) {
            joyinside_log_info(TAG, "aborted (by_wake=%d)", _b.stop_by_wake);
            long played = book_played_bytes_snapshot();
            /* Cloud stop: channel ours — self-clear + END. Wake abort: the
               new session owns the channel, so report only the saved snapshot. */
            if (!_b.stop_by_wake) {
                book_force_end_owned();
            }
            book_send_stop(id, cid, duration_s, stop_content_len, played, false);
        } else if (ret != 0) {
            /* All resume retries failed: hard-stop; a failed stream would play
               misaligned residue as noise after US673 underran. */
            joyinside_log_warn(TAG, "http download ret=%d, hard-stop US673 (not-finished)", ret);
            long played = book_played_bytes_snapshot();
            book_force_end_owned();
            book_send_stop(id, cid, duration_s, stop_content_len, played, false);
        } else if (dctx.pos == 0) {
            /* Zero-byte completion: don't report finished or the server advances
               to the next chapter; no data fed, so no reset/END. */
            joyinside_log_warn(TAG, "zero-byte download (empty/invalid URL), report not-finished");
            book_send_stop(id, cid, duration_s, stop_content_len,
                           book_played_bytes_snapshot(), false);
        } else {
            /* Natural EOF: mark all data queued and let US673 drain before END. */
            joyinside_log_info(TAG, "download EOF, draining US673");
            drv_us673_book_all_sent();
            book_wait_inactive(BOOK_DRAIN_WAIT_MS, &dctx);
            if (book_recover_restart(&dctx, &recovers)) {
                ret = 0;
                goto stream_again;
            }
            long played = book_played_bytes_snapshot();
            if (_b.stop_by_wake) {
                book_send_stop(id, cid, duration_s, stop_content_len, played, false);
            } else {
                bool drain_timed_out = drv_us673_book_drain_timed_out();
                bool drained = !drv_us673_is_playing() && !drain_timed_out;
                if (!drained || _b.stop_req) {
                    joyinside_log_warn(TAG, "book drain did not finish%s, force-ending player",
                                       drain_timed_out ? " (watchdog timeout)" : "");
                    book_force_end_owned();
                }
                book_send_stop(id, cid, duration_s, stop_content_len, played,
                               drained && !_b.stop_req);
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

/* Re-arm the keepalive one-shot esp_timer. Safe from any context (internally
   locked); "send then re-arm" never stacks pings. */
static void book_ping_rearm(void)
{
    esp_timer_stop(_b.ping_timer);   /* idempotent: error when not running, ignored */
    esp_timer_start_once(_b.ping_timer, (uint64_t)BOOK_PING_INTERVAL_MS * 1000);
}

/* esp_timer task: only give ping_sem — never the blocking WS write here. */
static void book_ping_timer_cb(void *arg)
{
    (void)arg;
    if (_b.ping_sem) {
        xSemaphoreGive(_b.ping_sem);
    }
}

/* Keepalive worker: does one uplink ping + re-arm. On a dedicated task because
   the WS write can block ~6s. */
static void book_ping_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (xSemaphoreTake(_b.ping_sem, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        /* Stop only when truly done (IDLE or stop_req) AND nothing pending —
           a chapter switch sets stop_req+pending together and must keep pinging. */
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
            /* WS write failures = session dead: stop the book and re-arming.
               Don't self-terminate while reconnect may still bring the link back. */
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

/* Lazy init on first play; called from the WS task, no concurrency. */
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
    /* Book task prio below WS_CLIENT so TLS decrypt can't starve WS ping/pong. */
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
    /* Ping worker prio above the downloader so the ping is not starved. */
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
                             const char *audio_url, bool include_tts, int duration_s)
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
    _b.duration_s  = duration_s > 0 ? duration_s : 0;
    xSemaphoreGive(_b.lock);
    return ESP_OK;
}

/* Clear the resume context; must hold _b.lock. */
static void book_resume_ctx_clear_locked(void)
{
    _b.start_off = 0;
    _b.start_content_len = 0;
    if (!_b.resume_pending && !_b.resume_url && !_b.resume_id && !_b.resume_cid) {
        return;
    }
    app_mem_free(_b.resume_url);
    app_mem_free(_b.resume_id);
    app_mem_free(_b.resume_cid);
    _b.resume_url = _b.resume_id = _b.resume_cid = NULL;
    _b.resume_off = 0;
    _b.resume_content_len = 0;
    _b.resume_duration_s = 0;
    _b.resume_pending = false;
}

esp_err_t ai_book_start(const char *id, const char *chapter_id,
                        const char *audio_url, bool include_tts, int duration_s)
{
    if (drv_us673_is_ota_running()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!id || !chapter_id || !audio_url) {
        return ESP_ERR_INVALID_ARG;
    }
    if (book_lazy_init() != 0) {
        return ESP_FAIL;
    }
    char *new_id = book_strdup(id);
    char *new_cid = book_strdup(chapter_id);
    char *new_url = book_strdup(audio_url);
    if (!new_id || !new_cid || !new_url) {
        app_mem_free(new_id);
        app_mem_free(new_cid);
        app_mem_free(new_url);
        return ESP_ERR_NO_MEM;
    }

    bool wake = false;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    if (_b.state != BOOK_IDLE) {
        _b.stop_req = true;
        wake = true;
        if (drv_us673_book_owns_player()) {
            long played = _b.dl_pos - drv_us673_pending_bytes();
            if (book_force_end_owned()) {
                _b.dl_pos = played > 0 ? played : 0;
            }
        }
    }
    app_mem_free(_b.id);
    app_mem_free(_b.chapter_id);
    app_mem_free(_b.url);
    _b.id = new_id;
    _b.chapter_id = new_cid;
    _b.url = new_url;
    _b.include_tts = include_tts;
    _b.duration_s = duration_s > 0 ? duration_s : 0;
    book_resume_ctx_clear_locked();
    _b.start_off = 0;
    _b.start_content_len = 0;
    _b.pending = true;
    _b.pending_tts_base_seq = _b.tts_audio_seq;
    xSemaphoreGive(_b.lock);

    if (wake) {
        book_wake_waiter();
    }
    _b.ping_fail = 0;
    book_ping_rearm();
    xSemaphoreGive(_b.start_sem);
    joyinside_log_info(TAG, "start: params applied atomically + play armed");
    return ESP_OK;
}

esp_err_t ai_book_play(void)
{
    if (drv_us673_is_ota_running()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (book_lazy_init() != 0) {
        return ESP_FAIL;
    }
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    if (_b.pending) {   /* fast chapter switch: the later one supersedes */
        joyinside_log_warn(TAG, "new play supersedes a not-yet-started chapter");
    }
    book_resume_ctx_clear_locked();   /* explicit new chapter -> void any pending resume */
    _b.start_off = 0;
    _b.start_content_len = 0;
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

/* Halt an in-flight chapter: cancel pending + abort the download. clear_resume
   voids a wake-armed resume (explicit stop); false keeps it for the teardown
   funnel. Inside _b.lock; does NOT touch stop_by_wake. */
static void book_halt_locked(bool clear_resume)
{
    _b.pending = false;   /* cancel a not-yet-started chapter: "PLAY(B) then STOP still plays B" */
    if (clear_resume) {
        book_resume_ctx_clear_locked();   /* explicit stop -> void any pending resume */
    }
    if (_b.state != BOOK_IDLE) {
        /* Leave stop_by_wake: the wake latch, cleared only at cycle start.
           Clearing it here would let abort reset a channel a new session owns. */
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

bool ai_book_body_is_streaming(void)
{
    return _b.inited && drv_us673_book_owns_player();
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

void ai_book_on_us673_restart(void)
{
    if (_b.inited && _b.state != BOOK_IDLE) {
        if (drv_us673_book_restart_pending()) {
            _b.restart_req = true;
        }
        book_wake_waiter();
    }
}

void ai_book_on_wake(void)
{
    if (!_b.inited) {
        return;
    }
    bool notify = false;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    bool superseded = _b.pending;
    _b.pending = false;   /* cancel a not-yet-started chapter: channel goes to the new session */
    if (_b.state != BOOK_IDLE && !_b.stop_by_wake) {
        /* Latch the first wake before the player ring can be reset. */
        _b.stop_by_wake = true;
        _b.stop_req = true;
        if (superseded) {
            book_resume_ctx_clear_locked();
            _b.start_off = 0;
            _b.start_content_len = 0;
            notify = true;
            joyinside_log_info(TAG, "on_wake: pending replacement canceled; outgoing chapter not resumable");
        } else {
        /* Snapshot the resume context. Breakpoint = dl_pos - pending, computed
           live (recv_cb stops at EOF while US673 still drains). MUST run before
           the ring is reset. */
        app_mem_free(_b.resume_url);
        app_mem_free(_b.resume_id);
        app_mem_free(_b.resume_cid);
        _b.resume_url = book_strdup(_b.url);
        _b.resume_id  = book_strdup(_b.id);
        _b.resume_cid = book_strdup(_b.chapter_id);
        _b.resume_duration_s = _b.duration_s;
        _b.resume_content_len = (int)_b.content_len;
        long pp = _b.dl_pos - drv_us673_pending_bytes();
        _b.resume_off = (pp > 0) ? pp : 0;
        _b.resume_pending = (_b.resume_url && _b.resume_id && _b.resume_cid);
            notify = true;
            joyinside_log_info(TAG, "on_wake: abort active book, resume armed off=%ld (state=%d)", _b.resume_off, _b.state);
        }
    } else if (_b.state == BOOK_IDLE) {
        joyinside_log_info(TAG, "on_wake: no active book (state=IDLE)");
    } else {
        joyinside_log_info(TAG, "on_wake: duplicate wake ignored (state=%d)", _b.state);
    }
    xSemaphoreGive(_b.lock);
    if (notify) {
        book_wake_waiter();
    }
}

esp_err_t ai_book_resume(void)
{
    if (drv_us673_is_ota_running()) {
        return ESP_ERR_INVALID_STATE;
    }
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
        _b.duration_s  = _b.resume_duration_s;
        _b.resume_duration_s = 0;
        _b.start_off   = _b.resume_off;   /* cycle-start uses this -> first GET Range-resumes from the breakpoint */
        _b.start_content_len = _b.resume_content_len;
        _b.resume_content_len = 0;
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
