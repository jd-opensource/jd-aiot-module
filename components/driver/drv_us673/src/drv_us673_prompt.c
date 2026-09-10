/*
 * US673 本地提示音模块。
 *
 * 本模块负责提示音文件校验与读取、静音前导帧插入、连续提示音排队，以及提示音抢占
 * 有声书后的结算与恢复。提示音请求由任意业务线程提交，但文件 IO 和阶段状态机仅在
 * play_engine 上下文运行，避免调用方阻塞或并发操作播放器。
 *
 * PST_STOPPING/STARTING/FEEDING/DRAINING 分别对应停止旧播放、等待首个 GET、按 GET
 * 供数和等待 0x020D。每个请求无论成功、失败或取消都必须调用 prompt_notify_done，
 * 从而平衡 pending/takeover_pending，并正确唤醒等待提示音全部结束的调用方。
 */
#include "drv_us673.h"

static const char *TAG = "us673_prompt";

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "app_mem.h"
#include "esp_timer.h"
#include "joyinside_log.h"

#define PROMPT_MOUNT_BASE        "/v/"
#define PROMPT_BUF_SIZE          (32 * 1024)
#define PROMPT_PATH_MAX          96
#define PROMPT_DEFERRED_MAX      4
#define PROMPT_STOP_WAIT_MS      1200
#define PROMPT_START_GET_WAIT_MS 1200
#define PROMPT_DRAIN_WAIT_MS     10000
#define PROMPT_START_RETRY       3
#define PROMPT_SILENCE_FRAMES    3

typedef enum {
    PST_IDLE = 0,                           /* 空闲，无当前提示音请求 */
    PST_STOPPING,                          /* 等待停止确认 */
    PST_STARTING,                          /* 等待首次GET */
    PST_FEEDING,                           /* 正在响应GET */
    PST_DRAINING,                          /* 等待播放完成 */
} prompt_stage_t;

typedef struct {
    uint32_t owner_gen;                    /* 请求所属播放器代际 */
    bool took_book;                        /* 是否加入书流接管批次 */
    uint32_t takeover_id;                  /* 接管批次编号 */
    char path[PROMPT_PATH_MAX];            /* 提示音完整路径 */
} prompt_request_t;

static struct {
    uint8_t *buf;                          /* 提示音数据 */
    int len;                               /* 有效字节数 */
    int read;                              /* 已发送字节数 */
    SemaphoreHandle_t idle_sem;            /* 全部请求终态信号 */
    SemaphoreHandle_t arb_mutex;           /* 保护仲裁计数 */
    uint32_t takeover_seq;                 /* 接管批次序号 */
    uint32_t takeover_active;              /* 当前接管批次 */
    int takeover_pending;                  /* 批次内未结算数 */
    int pending;                           /* 全部未结算数 */
    drv_us673_prompt_takeover_cb_t takeover_cb; /* 预留接管回调 */
    drv_us673_prompt_done_cb_t done_cb;     /* 终态回调 */
    void *cb_ctx;                          /* 回调上下文 */
    volatile prompt_stage_t stage;         /* 当前阶段 */
    prompt_request_t request;              /* 当前请求 */
    prompt_request_t deferred[PROMPT_DEFERRED_MAX]; /* 延后请求环 */
    int deferred_head;                     /* 延后环读位置 */
    int deferred_tail;                     /* 延后环写位置 */
    int deferred_count;                    /* 延后请求数 */
    int start_attempts;                    /* START尝试次数 */
    int64_t stage_since;                   /* 阶段开始时间 */
    bool resume_book;                      /* 结束后恢复书流 */
    bool follow_feed;                      /* 结束后继续云流 */
} s_prompt;

/* 切换提示音阶段并重置该阶段的超时起点。 */
static void prompt_stage_set(prompt_stage_t stage)
{
    s_prompt.stage = stage;
    s_prompt.stage_since = esp_timer_get_time();
}

/* 根据 MPEG 版本、Layer III 码率、采样率和 padding 计算单帧长度；非法头返回 0。 */
static int prompt_mp3_frame_len(const uint8_t *h)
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
    int sr = ver == 3 ? sr1[sri] : (ver == 2 ? sr2[sri] : sr25[sri]);
    if (br == 0 || sr == 0) {
        return 0;
    }
    return (ver == 3 ? 144 : 72) * br / sr + pad;
}

/* 校验提示音名称并拼成语音分区绝对路径，禁止路径分隔符越界访问。 */
static bool prompt_name_to_path(const char *name, char *out, int out_size)
{
    if (!name || name[0] == '\0' || strchr(name, '/')) {
        return false;
    }
    int n = snprintf(out, out_size, PROMPT_MOUNT_BASE "%s", name);
    return n > 0 && n < out_size;
}

/* 将提示音载入固定 PSRAM 缓冲并插入同参数静音前导帧。
 * 阶段一读取并裁剪到缓冲容量；阶段二扫描首个 MP3 同步头并解析帧长；阶段三在容量
 * 足够时后移原数据，以真实帧头构造静音帧。找不到合法帧或空间不足时保留原文件。 */
static int prompt_load_file(const char *path)
{
    /* 阶段一：一次性读取文件；达到上限时接受截断结果，避免动态扩容。 */
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        joyinside_log_warn(TAG, "Prompt file not found: %s", path);
        return -1;
    }
    int flen = fread(s_prompt.buf, 1, PROMPT_BUF_SIZE, fp);
    fclose(fp);
    if (flen <= 0) {
        return -1;
    }
    if (flen >= PROMPT_BUF_SIZE) {
        joyinside_log_warn(TAG, "Prompt %s >= %d bytes, truncated", path, PROMPT_BUF_SIZE);
    }

    /* 阶段二：跳过文件头杂项，定位首个候选同步字并验证完整 Layer III 帧头。 */
    int fs = 0;
    while (fs < flen - 1 && !(s_prompt.buf[fs] == 0xFF && (s_prompt.buf[fs + 1] & 0xE0) == 0xE0)) {
        fs++;
    }
    int frame_len = fs <= flen - 4 ? prompt_mp3_frame_len(s_prompt.buf + fs) : 0;
    if (frame_len <= 0) {
        return flen;
    }
    int silence_len = frame_len * PROMPT_SILENCE_FRAMES;
    if (flen + silence_len > PROMPT_BUF_SIZE) {
        return flen;
    }

    /* 阶段三：为静音帧腾出空间，复用真实帧头保持解码参数一致，负载清零。 */
    uint8_t header[4];
    memcpy(header, s_prompt.buf + fs, sizeof(header));
    memmove(s_prompt.buf + fs + silence_len, s_prompt.buf + fs, flen - fs);
    for (int i = 0; i < PROMPT_SILENCE_FRAMES; i++) {
        uint8_t *frame = s_prompt.buf + fs + i * frame_len;
        memcpy(frame, header, sizeof(header));
        memset(frame + sizeof(header), 0, frame_len - sizeof(header));
    }
    return flen + silence_len;
}

/* 将新请求加入已有的有声书接管批次，并增加该批次待结算计数。 */
static bool prompt_takeover_join(prompt_request_t *req)
{
    xSemaphoreTake(s_prompt.arb_mutex, portMAX_DELAY);
    bool joined = s_prompt.takeover_active != 0;
    if (joined) {
        req->took_book = true;
        req->takeover_id = s_prompt.takeover_active;
        s_prompt.takeover_pending++;
    }
    xSemaphoreGive(s_prompt.arb_mutex);
    return joined;
}

/* 为首个抢占书流的提示音创建新接管批次，并把当前请求记为批次首项。 */
static bool prompt_takeover_begin(prompt_request_t *req)
{
    xSemaphoreTake(s_prompt.arb_mutex, portMAX_DELAY);
    bool begun = s_prompt.takeover_active == 0;
    if (begun) {
        s_prompt.takeover_active = ++s_prompt.takeover_seq;
        req->took_book = true;
        req->takeover_id = s_prompt.takeover_active;
        s_prompt.takeover_pending = 1;
    }
    xSemaphoreGive(s_prompt.arb_mutex);
    return begun;
}

/* 统一结算提示音终态。
 * 先在锁内分别递减接管批次和全局 pending；批次最后一项触发一次 done 回调，全部请求
 * 归零时释放 idle_sem。所有成功、失败和取消路径都必须经过此函数以保持计数平衡。 */
static void prompt_notify_done(const prompt_request_t *req,
                               drv_us673_prompt_done_reason_t reason)
{
    bool notify = false;
    bool idle = false;
    xSemaphoreTake(s_prompt.arb_mutex, portMAX_DELAY);
    if (req->took_book && req->takeover_id != 0 &&
        req->takeover_id == s_prompt.takeover_active) {
        if (s_prompt.takeover_pending > 0) {
            s_prompt.takeover_pending--;
        }
        if (s_prompt.takeover_pending == 0) {
            s_prompt.takeover_active = 0;
            notify = true;
        }
    }
    if (s_prompt.pending > 0) {
        s_prompt.pending--;
        idle = s_prompt.pending == 0;
    }
    xSemaphoreGive(s_prompt.arb_mutex);
    if (notify && s_prompt.done_cb) {
        s_prompt.done_cb(true, reason, s_prompt.cb_ctx);
    }
    if (idle) {
        xSemaphoreGive(s_prompt.idle_sem);
    }
}

/* 注册提示音接管兼容回调、终态回调及其共享上下文。 */
void drv_us673_set_prompt_callbacks(drv_us673_prompt_takeover_cb_t takeover,
                                     drv_us673_prompt_done_cb_t done,
                                     void *ctx)
{
    /* takeover保持兼容，当前提示音路径不主动调用。 */
    s_prompt.takeover_cb = takeover;
    s_prompt.done_cb = done;
    s_prompt.cb_ctx = ctx;
}

/* 从任意业务线程提交提示音请求。
 * 先校验运行/OTA状态和文件名，再加入或创建书流接管批次；随后锁存 owner 代际、增加
 * pending 并投递 play_engine。投递失败也立即走统一结算，避免等待者永久阻塞。 */
bool drv_us673_play_prompt(const char *name)
{
    if (!us673_running()) {
        return false;
    }
    if (drv_us673_is_ota_running()) {
        joyinside_log_warn(TAG, "OTA in progress, dropping prompt: %s", name ? name : "(null)");
        return false;
    }

    prompt_request_t req = {0};
    if (!prompt_name_to_path(name, req.path, sizeof(req.path))) {
        joyinside_log_warn(TAG, "Play prompt: bad name %s", name ? name : "(null)");
        return false;
    }
    bool joined = prompt_takeover_join(&req);
    if (!joined && drv_us673_book_owns_player() && !prompt_takeover_begin(&req)) {
        (void)prompt_takeover_join(&req);
    }
    if (drv_us673_is_ota_running()) {
        joyinside_log_warn(TAG, "OTA started while queuing prompt, dropped %s", req.path);
        prompt_notify_done(&req, DRV_US673_PROMPT_DONE_CANCELED);
        return false;
    }

    req.owner_gen = play_owner_generation();
    xSemaphoreTake(s_prompt.arb_mutex, portMAX_DELAY);
    bool was_idle = s_prompt.pending == 0;
    s_prompt.pending++;
    if (was_idle) {
        xSemaphoreTake(s_prompt.idle_sem, 0);
    }
    xSemaphoreGive(s_prompt.arb_mutex);
    if (!us673_play_prompt_enqueue((const uint8_t *)&req, sizeof(req))) {
        joyinside_log_warn(TAG, "Play prompt: engine queue full, dropped %s", req.path);
        prompt_notify_done(&req, DRV_US673_PROMPT_DONE_CANCELED);
        return false;
    }
    return true;
}

/* 阻塞等待全部已受理提示音进入终态；循环复查 pending 以容忍旧信号和并发提交。 */
bool drv_us673_wait_prompts_idle(uint32_t timeout_ms)
{
    if (!us673_running() || !s_prompt.arb_mutex || !s_prompt.idle_sem) {
        return false;
    }
    TickType_t started = xTaskGetTickCount();
    TickType_t timeout = pdMS_TO_TICKS(timeout_ms);
    for (;;) {
        xSemaphoreTake(s_prompt.arb_mutex, portMAX_DELAY);
        bool idle = s_prompt.pending == 0;
        xSemaphoreGive(s_prompt.arb_mutex);
        if (idle) {
            return true;
        }
        TickType_t elapsed = xTaskGetTickCount() - started;
        if (elapsed >= timeout ||
            xSemaphoreTake(s_prompt.idle_sem, timeout - elapsed) != pdTRUE) {
            return false;
        }
    }
}

/* 当前提示音忙时把请求追加到 play_engine 私有延后环；满时由调用者取消结算。 */
static bool prompt_defer(const prompt_request_t *req)
{
    if (s_prompt.deferred_count >= PROMPT_DEFERRED_MAX) {
        joyinside_log_warn(TAG, "Prompt deferred queue full: %s", req->path);
        return false;
    }
    s_prompt.deferred[s_prompt.deferred_tail] = *req;
    s_prompt.deferred_tail = (s_prompt.deferred_tail + 1) % PROMPT_DEFERRED_MAX;
    s_prompt.deferred_count++;
    return true;
}

/* 在 play_engine 中启动一个提示音请求。
 * 阶段一在文件 IO 前后各校验 owner 代际，淘汰等待期间失效的请求；阶段二准备播放器
 * 抢占并记录是否需恢复书流；阶段三进入 STOPPING，发送中断命令等待旧播放结束确认。 */
static void prompt_begin(const prompt_request_t *req)
{
    if (req->owner_gen != play_owner_generation()) {
        joyinside_log_info(TAG, "Prompt canceled before start: %s", req->path);
        prompt_notify_done(req, DRV_US673_PROMPT_DONE_CANCELED);
        return;
    }
    int len = prompt_load_file(req->path);
    if (len <= 0) {
        prompt_notify_done(req, DRV_US673_PROMPT_DONE_FAILED);
        return;
    }
    if (req->owner_gen != play_owner_generation()) {
        joyinside_log_info(TAG, "Prompt canceled while loading: %s", req->path);
        prompt_notify_done(req, DRV_US673_PROMPT_DONE_CANCELED);
        return;
    }

    bool resume_book = false;
    if (!us673_play_prompt_prepare(req->owner_gen, req->took_book, &resume_book)) {
        prompt_notify_done(req, DRV_US673_PROMPT_DONE_CANCELED);
        return;
    }
    if (resume_book) {
        s_prompt.resume_book = true;
    }
    s_prompt.len = len;
    s_prompt.read = 0;
    s_prompt.request = *req;
    joyinside_log_info(TAG, "Prompt play: %s (%d bytes)", req->path, len);
    prompt_stage_set(PST_STOPPING);
    cias_send_options_t options = {
        .owner_fixed = true,
        .owner_gen = req->owner_gen,
    };
    if (!cias_send(BYLE_CODEC_INTERRUPT_TTS_PLAY, DEF_FILL, 0, NULL, &options)) {
        joyinside_log_warn(TAG, "Prompt stop control queue full: %s", req->path);
    }
}

/* 按 FIFO 取出延后请求；跳过在启动检查中已取消的项，直到真正启动一项或队列为空。 */
static bool prompt_start_next(void)
{
    while (s_prompt.deferred_count > 0) {
        prompt_request_t next = s_prompt.deferred[s_prompt.deferred_head];
        s_prompt.deferred_head = (s_prompt.deferred_head + 1) % PROMPT_DEFERRED_MAX;
        s_prompt.deferred_count--;
        prompt_begin(&next);
        if (s_prompt.stage != PST_IDLE) {
            return true;
        }
    }
    return false;
}

/* 逐项取消并结算全部延后请求，最后复位延后环游标。 */
static void prompt_cancel_deferred(void)
{
    while (s_prompt.deferred_count > 0) {
        prompt_request_t req = s_prompt.deferred[s_prompt.deferred_head];
        s_prompt.deferred_head = (s_prompt.deferred_head + 1) % PROMPT_DEFERRED_MAX;
        s_prompt.deferred_count--;
        prompt_notify_done(&req, DRV_US673_PROMPT_DONE_CANCELED);
    }
    s_prompt.deferred_head = 0;
    s_prompt.deferred_tail = 0;
}

/* 返回提示音状态机是否持有当前请求。 */
bool us673_prompt_active(void)
{
    return s_prompt.stage != PST_IDLE;
}

/* 返回当前是否正在等待旧播放停止或提示音播放完成的 0x020D。 */
bool us673_prompt_waiting_end(void)
{
    return s_prompt.stage == PST_STOPPING || s_prompt.stage == PST_DRAINING;
}

/* 标记提示音批次结束后继续原云音频流。 */
void us673_prompt_mark_follow_feed(void)
{
    s_prompt.follow_feed = true;
}

/* 清除书流恢复和云流续播标记，隔离前一播放轮次。 */
void us673_prompt_clear_continuation(void)
{
    s_prompt.resume_book = false;
    s_prompt.follow_feed = false;
}

/* 在 play_engine 中消费序列化请求：空闲时立即启动，忙时入延后环，满则取消结算。 */
void us673_prompt_engine_request(const uint8_t *data, uint16_t len)
{
    if (!data || len != sizeof(prompt_request_t)) {
        return;
    }
    const prompt_request_t *req = (const prompt_request_t *)data;
    if (!us673_prompt_active()) {
        prompt_begin(req);
    } else if (!prompt_defer(req)) {
        prompt_notify_done(req, DRV_US673_PROMPT_DONE_CANCELED);
    }
}

/* 处理 US673 的 GET 请求并推进供数状态机。
 * 首个 GET 将 STARTING 转为 FEEDING；之后每次最多发送一个 CIAS 载荷块。文件全部送完
 * 后发送 END 并进入 DRAINING，等待真正的播放完成事件，而不是把“已发送”当“已播放”。 */
bool us673_prompt_on_get(void)
{
    if (!us673_prompt_active()) {
        return false;
    }
    if (s_prompt.stage == PST_STARTING) {
        prompt_stage_set(PST_FEEDING);
    }
    if (s_prompt.stage != PST_FEEDING) {
        return true;
    }

    int remain = s_prompt.len - s_prompt.read;
    if (remain > 0) {
        int send_len = remain > CIAS_MAX_DATA_LEN ? CIAS_MAX_DATA_LEN : remain;
        if (!us673_play_prompt_send_chunk(s_prompt.buf + s_prompt.read, send_len)) {
            return true;
        }
        s_prompt.read += send_len;
        if (s_prompt.read < s_prompt.len) {
            return true;
        }
    }
    if (us673_play_prompt_send_end()) {
        prompt_stage_set(PST_DRAINING);
    }
    return true;
}

/* 处理 US673 的播放结束通知。
 * STOPPING 收到的是旧播放停止确认，此时发送 START 并转入 STARTING；DRAINING 收到的才是
 * 当前提示音完成，先结算当前请求，再启动后继；无后继时统一恢复书流或云流。 */
bool us673_prompt_on_tts_end(void)
{
    if (s_prompt.stage == PST_STOPPING) {
        prompt_stage_set(PST_STARTING);
        s_prompt.start_attempts = 0;
        cias_send_options_t options = {
            .owner_fixed = true,
            .owner_gen = s_prompt.request.owner_gen,
        };
        if (!cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL,
                       &options)) {
            joyinside_log_warn(TAG, "Prompt START control queue full: %s", s_prompt.request.path);
        }
        return true;
    }
    if (s_prompt.stage == PST_IDLE) {
        return false;
    }
    if (s_prompt.stage != PST_DRAINING) {
        return true;
    }

    prompt_stage_set(PST_IDLE);
    s_prompt.len = 0;
    s_prompt.read = 0;
    us673_play_prompt_drained();
    /* 保持旧顺序：先结算通知，再启动后继或恢复。 */
    prompt_notify_done(&s_prompt.request, DRV_US673_PROMPT_DONE_PLAYED);
    if (!prompt_start_next()) {
        us673_play_prompt_complete(s_prompt.resume_book, s_prompt.follow_feed);
        s_prompt.resume_book = false;
        s_prompt.follow_feed = false;
    }
    return true;
}

/* 取消当前及全部延后提示音，逐项结算后清空数据和续播状态。 */
void us673_prompt_cancel_all(void)
{
    if (us673_prompt_active()) {
        prompt_notify_done(&s_prompt.request, DRV_US673_PROMPT_DONE_CANCELED);
        prompt_stage_set(PST_IDLE);
    }
    prompt_cancel_deferred();
    s_prompt.len = 0;
    s_prompt.read = 0;
    s_prompt.resume_book = false;
    s_prompt.follow_feed = false;
}

/* 收敛任一阶段超时：通知播放核心做恢复，失败结算当前请求，再尝试后继。
 * 仅 START 多次得不到 GET 时要求重置播放环；停止确认和排空超时沿用现有环内容策略。 */
static void prompt_timeout_finish(const char *reason, bool reset_ring)
{
    us673_play_prompt_timeout(reason);
    s_prompt.len = 0;
    s_prompt.read = 0;
    prompt_stage_set(PST_IDLE);
    /* 超时同样先结算通知，再启动后继或恢复。 */
    prompt_notify_done(&s_prompt.request, DRV_US673_PROMPT_DONE_FAILED);
    if (!prompt_start_next()) {
        us673_play_prompt_failed(s_prompt.resume_book, reset_ring);
        s_prompt.resume_book = false;
        s_prompt.follow_feed = false;
    }
}

/* 周期检查提示音状态机超时。
 * STOPPING 等旧流结束确认；STARTING 等首个 GET，超时会重新发送 START 且总尝试次数受限；
 * DRAINING 等提示音播放完成。FEEDING 的节奏由 GET 驱动，不使用墙钟超时。 */
void us673_prompt_tick(void)
{
    if (!us673_prompt_active()) {
        return;
    }
    int64_t elapsed_ms = (esp_timer_get_time() - s_prompt.stage_since) / 1000;
    switch (s_prompt.stage) {
    case PST_STOPPING:
        if (elapsed_ms >= PROMPT_STOP_WAIT_MS) {
            prompt_timeout_finish("prompt stop confirm timeout", false);
        }
        break;
    case PST_STARTING:
        if (elapsed_ms >= PROMPT_START_GET_WAIT_MS) {
            if (++s_prompt.start_attempts < PROMPT_START_RETRY) {
                prompt_stage_set(PST_STARTING);
                cias_send_options_t options = {
                    .owner_fixed = true,
                    .owner_gen = s_prompt.request.owner_gen,
                };
                if (!cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL,
                               &options)) {
                    joyinside_log_warn(TAG, "Prompt START control queue full: %s", s_prompt.request.path);
                }
            } else {
                joyinside_log_warn(TAG, "Prompt START never got GET, US673 declined; back to IDLE");
                prompt_timeout_finish(NULL, true);
            }
        }
        break;
    case PST_DRAINING:
        if (elapsed_ms >= PROMPT_DRAIN_WAIT_MS) {
            prompt_timeout_finish("prompt play-done timeout", false);
        }
        break;
    default:
        break;
    }
}

/* 初始化提示音状态、PSRAM 文件缓冲、仲裁互斥锁和空闲信号量。 */
esp_err_t us673_prompt_init(void)
{
    memset(&s_prompt, 0, sizeof(s_prompt));
    s_prompt.buf = app_mem_alloc_psram(PROMPT_BUF_SIZE);
    s_prompt.arb_mutex = xSemaphoreCreateMutex();
    s_prompt.idle_sem = xSemaphoreCreateBinary();
    if (!s_prompt.buf || !s_prompt.arb_mutex || !s_prompt.idle_sem) {
        us673_prompt_deinit();
        return ESP_ERR_NO_MEM;
    }
    app_mem_pool_register("us673_prompt_buf", s_prompt.buf, PROMPT_BUF_SIZE);
    return ESP_OK;
}

/* 释放提示音同步原语和 PSRAM 缓冲；允许部分初始化失败后安全调用。 */
void us673_prompt_deinit(void)
{
    if (s_prompt.idle_sem) {
        vSemaphoreDelete(s_prompt.idle_sem);
        s_prompt.idle_sem = NULL;
    }
    if (s_prompt.arb_mutex) {
        vSemaphoreDelete(s_prompt.arb_mutex);
        s_prompt.arb_mutex = NULL;
    }
    if (s_prompt.buf) {
        app_mem_free(s_prompt.buf);
        s_prompt.buf = NULL;
    }
}
