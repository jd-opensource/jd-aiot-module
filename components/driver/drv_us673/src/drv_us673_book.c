/*
 * US673 有声书播放适配模块。
 *
 * 本模块只拥有有声书专属状态：章节 EOF、预缓冲、欠载恢复、流首 MP3 对齐、提示音
 * 插播后的续播信息，以及需要同步等待的关键控制结果。公共播放环仍由 play 模块拥有，
 * 本模块只能通过 us673_play_book_* 窄接口访问，避免形成第二个播放器状态源。
 *
 * 外部线程只负责投递书流数据和控制请求；所有会改变播放环及书流生命周期的动作最终
 * 都在 play_engine 上下文执行。force_end/recover 使用序号和信号量等待对应控制完成，
 * 防止把迟到的旧结果误认为当前请求成功。
 */
#include "drv_us673.h"

static const char *TAG = "us673_book";

#include <string.h>

#include "app_mem.h"
#include "esp_timer.h"
#include "joyinside_log.h"

#define BOOK_RESUME_SCRATCH_SIZE (BOOK_LEAD_SCAN_MAX + BOOK_MP3_FRAME_MAX)

static struct {
    bool book_eof;                  /* 章节数据已写完 */
    bool underrun;                  /* 欠载后等待重缓冲 */
    bool drain_timed_out;           /* 排空等待已超时 */
    volatile bool is_book;          /* 当前轮次为书流 */
    bool book_lead_pending;         /* 等待双帧边界 */
    int book_skip;                  /* 待跳过ID3字节 */
    bool prebuffering;              /* 正在预缓冲 */
    int prebuffer_target;           /* 预缓冲目标字节 */
    int64_t prebuf_since;           /* 预缓冲开始时间 */
    bool followup_mic;              /* 书后回复完成开麦 */
    uint8_t book_lead_buf[BOOK_LEAD_SCAN_MAX]; /* 流首扫描缓存 */
    int book_lead_len;              /* 流首缓存长度 */
    uint8_t *resume_buf;            /* 插播恢复对齐缓存 */
    SemaphoreHandle_t ctrl_mutex;   /* 串行等待关键控制完成 */
    SemaphoreHandle_t ctrl_done;    /* 关键控制完成信号 */
    uint32_t ctrl_seq;              /* 关键控制请求序号 */
    volatile uint32_t ctrl_done_seq;/* 最近完成请求序号 */
    volatile bool ctrl_status;      /* 最近关键控制结果 */
} s_book;

/* 解析单个 MP3 Layer III 帧长度。
 * 这里只读取帧头中的 MPEG 版本、码率、采样率和 padding；返回 0 表示当前四字节
 * 不能构成受支持的帧头。结果用于边界定位，不负责完整 MP3 解码。 */
static int book_mp3_frame_len(const uint8_t *h)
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

/* 在扫描窗口中寻找两个连续且编码参数一致的 MP3 帧。
 * 第一帧长度用于推导第二帧位置；只有版本、层和采样率也相符时才确认边界，降低把
 * ID3 内容或压缩数据中的 0xFFE 误判成帧同步字的概率。成功时返回第一帧长度，并通过
 * out_fs 返回帧首偏移；数据不足或未找到可靠帧对时返回 0。 */
static int book_find_frame_pair(const uint8_t *buf, int len, int *out_fs)
{
    int fs = 0;
    while (fs < len - 1) {
        if (!(buf[fs] == 0xFF && (buf[fs + 1] & 0xE0) == 0xE0)) {
            fs++;
            continue;
        }
        if (fs > len - 4) {
            break;
        }
        int f1 = book_mp3_frame_len(buf + fs);
        if (f1 <= 0 || f1 > BOOK_MP3_FRAME_MAX) {
            fs++;
            continue;
        }
        if (fs + f1 + 3 > len) {
            fs++;
            continue;
        }
        const uint8_t *h2 = buf + fs + f1;
        if (h2[0] != 0xFF || (h2[1] & 0xE0) != 0xE0 || book_mp3_frame_len(h2) <= 0 ||
            (buf[fs + 1] & 0x1E) != (h2[1] & 0x1E) ||
            (buf[fs + 2] & 0x0C) != (h2[2] & 0x0C)) {
            fs++;
            continue;
        }
        *out_fs = fs;
        return f1;
    }
    return 0;
}

/* 解析完整 ID3v2 头声明的总占用长度。
 * 标签主体长度采用四字节 synchsafe 编码；若 footer 标志置位，再计入 10 字节尾部。
 * 数据不足、签名不符或版本非法时返回 0，调用方随后按普通 MP3 数据扫描。 */
static int book_id3v2_len(const uint8_t *data, int len)
{
    if (len < 10 || data[0] != 'I' || data[1] != 'D' || data[2] != '3' ||
        data[3] == 0xFF || data[3] < 2) {
        return 0;
    }
    int size = ((data[6] & 0x7F) << 21) | ((data[7] & 0x7F) << 14) |
               ((data[8] & 0x7F) << 7) | (data[9] & 0x7F);
    return 10 + size + ((data[5] & 0x10) ? 10 : 0);
}

/* 处理章节流首：先跨分片跳过 ID3v2，再寻找两个连续且参数一致的 MP3 帧。
 * 找到可靠边界后插入静音前导帧并把缓存数据写入公共播放环；扫描窗口耗尽时退化为
 * 原样送入，避免因异常文件头永久阻塞章节播放。返回值是实际写入播放环的字节数。 */
static int book_lead_feed(const uint8_t *data, int len)
{
    int written = 0;

    /* 阶段一：仅在流首缓存尚空时识别 ID3v2。标签总长可能大于当前分片，因此把剩余
     * 待跳过字节记录在 book_skip，后续分片继续消费而不写入播放环。 */
    if (s_book.book_skip == 0 && s_book.book_lead_len == 0 && len >= 10) {
        int tag = book_id3v2_len(data, len);
        if (tag > 0) {
            s_book.book_skip = tag;
            joyinside_log_info(TAG, "Audiobook ID3v2 tag %d bytes, skip", s_book.book_skip);
        }
    }
    if (s_book.book_skip > 0) {
        int skip = len > s_book.book_skip ? s_book.book_skip : len;
        data += skip;
        len -= skip;
        s_book.book_skip -= skip;
        if (len == 0) {
            return 0;
        }
    }

    /* 阶段二：跨任意数量的输入分片累计流首字节，直到找到可信帧对或扫描窗口耗尽。
     * 窗口耗尽时原样写回已缓存数据，宁可交由解码器容错，也不能永久卡住书流。 */
    while (s_book.book_lead_pending && len > 0) {
        int room = BOOK_LEAD_SCAN_MAX - s_book.book_lead_len;
        if (room <= 0) {
            joyinside_log_warn(TAG, "Audiobook lead scan window exhausted, feed raw");
            us673_play_book_ring_write(s_book.book_lead_buf, s_book.book_lead_len);
            written += s_book.book_lead_len;
            s_book.book_lead_len = 0;
            s_book.book_lead_pending = false;
            break;
        }
        int n = len > room ? room : len;
        memcpy(s_book.book_lead_buf + s_book.book_lead_len, data, n);
        s_book.book_lead_len += n;
        data += n;
        len -= n;

        /* 阶段三：确认边界后复制真实帧头并构造若干同参数静音帧，先送静音再送从
         * frame_start 开始的真实缓存，给 US673 解码器稳定的起播前导。 */
        int frame_start = 0;
        int frame_len = book_find_frame_pair(s_book.book_lead_buf, s_book.book_lead_len,
                                             &frame_start);
        if (frame_len > 0) {
            memcpy(s_book.resume_buf, s_book.book_lead_buf + frame_start, 4);
            memset(s_book.resume_buf + 4, 0, frame_len - 4);
            for (int i = 0; i < BOOK_SILENCE_FRAMES; i++) {
                us673_play_book_ring_write(s_book.resume_buf, frame_len);
                written += frame_len;
            }
            us673_play_book_ring_write(s_book.book_lead_buf + frame_start,
                                       s_book.book_lead_len - frame_start);
            written += s_book.book_lead_len - frame_start;
            s_book.book_lead_len = 0;
            s_book.book_lead_pending = false;
        }
    }
    /* 阶段四：首部对齐完成后，剩余当前分片可直接进入公共播放环。 */
    if (len > 0) {
        us673_play_book_ring_write(data, len);
        written += len;
    }
    return written;
}

/* 提示音抢占结束后重新对齐书流环形缓冲。
 * 阶段一仅窥视、不消费最多一个扫描窗口；阶段二确认连续帧边界并丢弃边界前残片；
 * 阶段三在环首前插同参数静音帧，避免解码器从被抢占的半帧恢复时产生爆音。 */
static void book_align_prompt_resume(void)
{
    int scan_len = us673_play_book_ring_used();
    if (scan_len > BOOK_LEAD_SCAN_MAX) {
        scan_len = BOOK_LEAD_SCAN_MAX;
    }
    if (scan_len < 8 || !s_book.resume_buf) {
        return;
    }
    scan_len = us673_play_book_ring_peek(s_book.resume_buf, scan_len);
    int frame_start = 0;
    int frame_len = book_find_frame_pair(s_book.resume_buf, scan_len, &frame_start);
    if (frame_len <= 0) {
        joyinside_log_warn(TAG, "Audiobook resume frame not found, feed raw");
        return;
    }
    uint8_t header[4];
    memcpy(header, s_book.resume_buf + frame_start, sizeof(header));
    if (frame_start > 0) {
        us673_play_book_ring_drop(frame_start);
    }
    for (int i = 0; i < BOOK_SILENCE_FRAMES; i++) {
        uint8_t *frame = s_book.resume_buf + i * frame_len;
        memcpy(frame, header, sizeof(header));
        memset(frame + sizeof(header), 0, frame_len - sizeof(header));
    }
    int silence_len = frame_len * BOOK_SILENCE_FRAMES;
    if (!us673_play_book_ring_prepend(s_book.resume_buf, silence_len)) {
        joyinside_log_warn(TAG, "Audiobook resume silence prepend failed");
        return;
    }
    us673_play_book_stat_add_in(silence_len);
    joyinside_log_info(TAG, "Audiobook resume aligned, drop=%d frame=%d silence=%d",
                       frame_start, frame_len, BOOK_SILENCE_FRAMES);
}

/* 初始化有声书私有状态、恢复对齐暂存区和同步控制原语。 */
esp_err_t us673_book_init(void)
{
    memset(&s_book, 0, sizeof(s_book));
    s_book.resume_buf = app_mem_alloc_psram(BOOK_RESUME_SCRATCH_SIZE);
    s_book.ctrl_mutex = xSemaphoreCreateMutex();
    s_book.ctrl_done = xSemaphoreCreateBinary();
    if (!s_book.resume_buf || !s_book.ctrl_mutex || !s_book.ctrl_done) {
        us673_book_deinit();
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/* 释放同步原语与 PSRAM 暂存区；允许在部分初始化失败后调用。 */
void us673_book_deinit(void)
{
    if (s_book.ctrl_done) {
        vSemaphoreDelete(s_book.ctrl_done);
        s_book.ctrl_done = NULL;
    }
    if (s_book.ctrl_mutex) {
        vSemaphoreDelete(s_book.ctrl_mutex);
        s_book.ctrl_mutex = NULL;
    }
    if (s_book.resume_buf) {
        app_mem_free(s_book.resume_buf);
        s_book.resume_buf = NULL;
    }
}

/* 同步执行必须获知结果的书流控制。
 * ctrl_mutex 保证同一时刻只有一个等待者；递增序号用于过滤迟到确认。消息仍由
 * play_engine 串行执行，调用线程最多等待 1 秒，不直接修改播放器状态。 */
static bool book_ctrl_wait(uint16_t ctrl, uint32_t arg)
{
    if (!us673_running() || !s_book.ctrl_mutex || !s_book.ctrl_done) {
        return false;
    }
    xSemaphoreTake(s_book.ctrl_mutex, portMAX_DELAY);
    (void)xSemaphoreTake(s_book.ctrl_done, 0);
    uint32_t seq = ++s_book.ctrl_seq;
    bool posted = us673_play_book_post_ctrl_sync(ctrl, arg, seq);
    bool done = posted && xSemaphoreTake(s_book.ctrl_done, pdMS_TO_TICKS(1000)) == pdTRUE;
    bool ok = done && s_book.ctrl_done_seq == seq && s_book.ctrl_status;
    xSemaphoreGive(s_book.ctrl_mutex);
    return ok;
}

/* 由 play_engine 回填同步控制结果，并唤醒等待相同序号的调用者。 */
void us673_book_ctrl_complete(uint32_t seq, bool status)
{
    if (seq == 0 || !s_book.ctrl_done) {
        return;
    }
    s_book.ctrl_status = status;
    s_book.ctrl_done_seq = seq;
    xSemaphoreGive(s_book.ctrl_done);
}

/* 校验书流分片长度和 OTA 互斥条件，并按序投递给 play_engine。 */
bool drv_us673_play_feed_book(const uint8_t *data, int len)
{
    if (drv_us673_is_ota_running() || len <= 0 || len > PLAY_DATA_MAX_LEN) {
        return false;
    }
    /* 与SET_BOOK进入同一队列，由actor按序校验书流归属，避免首包竞态。 */
    return us673_play_book_post_feed(data, (uint16_t)len);
}

/* 同步要求 play_engine 强制结束当前书流；返回控制动作是否确认成功。 */
bool drv_us673_book_force_end(void)
{
    return book_ctrl_wait(PC_FORCE_END, 0);
}

/* 在书流仍持有播放器时同步请求恢复，并绑定当前 owner 代际防止误恢复。 */
bool drv_us673_book_recover(void)
{
    if (!drv_us673_book_owns_player()) {
        joyinside_log_warn(TAG, "book recover skipped: channel not held by book");
        return false;
    }
    return book_ctrl_wait(PC_RECOVER, play_owner_generation());
}

/* 异步切换后续播放数据是否属于有声书，由 play_engine 顺序生效。 */
bool drv_us673_set_book(bool is_book)
{
    return us673_play_book_post_ctrl(PC_SET_BOOK, is_book ? 1U : 0U);
}

/* 设置书流起播及欠载恢复的预缓冲阈值，并限制在播放环高水位以内。 */
void drv_us673_set_book_prebuffer_bytes(int bytes)
{
    if (bytes <= 0) {
        bytes = DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES;
    } else if (bytes > DRV_US673_PLAY_RING_HIGH_WATER_BYTES) {
        bytes = DRV_US673_PLAY_RING_HIGH_WATER_BYTES;
    }
    us673_play_book_post_ctrl(PC_SET_PREBUF, (uint32_t)bytes);
}

/* 标记本轮书后回复完成时需要恢复麦克风。 */
void drv_us673_arm_book_followup(void)
{
    us673_play_book_post_ctrl(PC_ARM_FOLLOWUP, 0);
}

/* 清除书后回复完成开麦标记，防止旧轮次影响后续播放。 */
void drv_us673_clear_book_followup(void)
{
    us673_play_book_post_ctrl(PC_CLEAR_FOLLOWUP, 0);
}

/* 返回当前 play_engine 轮次是否被标记为有声书流。 */
bool drv_us673_is_book(void)
{
    return s_book.is_book;
}

/* 同时检查书流标记和播放器通道所有权，判断书流能否执行恢复或强制结束。 */
bool drv_us673_book_owns_player(void)
{
    return s_book.is_book && us673_play_book_channel_owned();
}

/* 通知 play_engine 当前章节数据已全部提交，随后由播放环继续排空。 */
bool drv_us673_book_all_sent(void)
{
    return us673_play_book_post_ctrl(PC_BOOK_ALL_SENT, 0);
}

/* 返回最近一次书流排空是否因等待超时而结束。 */
bool drv_us673_book_drain_timed_out(void)
{
    return s_book.drain_timed_out;
}

/* 在 play_engine 中写入书流首部分片，并返回本次真正进入播放环的字节数。 */
int us673_book_write_lead(const uint8_t *data, int len)
{
    return book_lead_feed(data, len);
}

/* 返回流首是否仍在等待可靠 MP3 双帧边界。 */
bool us673_book_lead_pending(void)
{
    return s_book.book_lead_pending;
}

/* 返回章节上游是否已明确送完全部数据。 */
bool us673_book_eof(void)
{
    return s_book.book_eof;
}

/* 在预缓冲阶段决定是否继续拦住 GET 供数。
 * 首次检查时启动最长等待计时器；达到目标字节、章节已 EOF，或等待超时且已有可播数据
 * 时解除拦截。超时降级允许小缓冲起播，避免短章节或慢网络永久等待。 */
bool us673_book_prebuffer_hold(int ring_used)
{
    if (!s_book.is_book || !s_book.prebuffering) {
        return false;
    }
    if (s_book.prebuf_since == 0) {
        s_book.prebuf_since = esp_timer_get_time();
        us673_play_book_prebuffer_timer_arm();
    }
    int target = s_book.prebuffer_target > 0 ? s_book.prebuffer_target
                                             : DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES;
    bool full = ring_used >= target;
    bool held = (esp_timer_get_time() - s_book.prebuf_since) >= CIAS_BOOK_PREBUF_MAX_HOLD_US;
    bool degraded = held && ring_used > 0;
    if (!full && !s_book.book_eof && !degraded) {
        return true;
    }
    s_book.prebuffering = false;
    s_book.prebuf_since = 0;
    us673_play_book_prebuffer_timer_disarm();
    joyinside_log_info(TAG, "Audiobook prebuffer %s (%d/%d bytes), serving",
                       full ? "ready" : (s_book.book_eof ? "EOF" : "timeout-degraded"),
                       ring_used, target);
    return false;
}

/* 播放环在章节未结束时耗尽：锁存一次欠载并重新进入预缓冲，等待数据恢复到阈值。 */
void us673_book_on_empty(void)
{
    if (!s_book.is_book || s_book.book_eof || s_book.underrun) {
        return;
    }
    s_book.underrun = true;
    s_book.prebuffering = true;
    s_book.prebuf_since = 0;
    int target = s_book.prebuffer_target > 0 ? s_book.prebuffer_target
                                             : DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES;
    joyinside_log_warn(TAG, "Audiobook underrun: empty and chapter not done, rebuffer to %dKB",
                       target / 1024);
}

/* 第一块恢复数据成功送出后清除欠载标记。 */
void us673_book_on_data_sent(void)
{
    if (s_book.underrun) {
        s_book.underrun = false;
        joyinside_log_info(TAG, "Audiobook pool recovered (underrun end)");
    }
}

/* 上游重新打开章节流时撤销旧 EOF，允许继续接收数据。 */
void us673_book_on_stream_reopened(void)
{
    s_book.book_eof = false;
}

/* 新书流正式起播时清除上一轮欠载状态。 */
void us673_book_on_stream_started(void)
{
    s_book.underrun = false;
}

/* 在 play_engine 中应用书流模式切换，并重置该轮流首、预缓冲和续播状态。 */
void us673_book_ctrl_set(bool is_book)
{
    us673_play_book_prebuffer_timer_disarm();
    s_book.is_book = is_book;
    s_book.prebuffering = is_book;
    s_book.prebuffer_target = is_book ? DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES : 0;
    s_book.prebuf_since = 0;
    s_book.book_lead_pending = is_book;
    s_book.book_skip = 0;
    s_book.book_lead_len = 0;
    us673_prompt_clear_continuation();
    if (is_book) {
        s_book.drain_timed_out = false;
        s_book.followup_mic = false;
        us673_clear_restarted();
    } else {
        s_book.underrun = false;
    }
}

/* 在 play_engine 中标记章节 EOF，立即尝试服务残留 GET 并释放上行占用。 */
void us673_book_ctrl_all_sent(void)
{
    s_book.book_eof = true;
    us673_play_book_serve_get();
    us673_play_book_release_uplink();
}

/* 在书流有效期间应用新的预缓冲字节阈值。 */
void us673_book_ctrl_set_prebuffer(uint32_t bytes)
{
    if (s_book.is_book && bytes > 0) {
        s_book.prebuffer_target = (int)bytes;
    }
}

/* 在 play_engine 中强制结束仍占用播放器的书流，并清空本轮缓冲控制状态。 */
bool us673_book_ctrl_force_end(void)
{
    if (!drv_us673_book_owns_player()) {
        return true;
    }
    if (!us673_play_book_force_end_core()) {
        return false;
    }
    s_book.is_book = false;
    s_book.prebuffering = false;
    s_book.prebuf_since = 0;
    s_book.underrun = false;
    s_book.book_eof = false;
    return true;
}

/* 仅在 owner 代际仍匹配时恢复书流核心，并重新建立预缓冲和流首对齐状态。 */
bool us673_book_ctrl_recover(uint32_t owner_gen)
{
    if (!s_book.is_book || play_owner_generation() != owner_gen) {
        return false;
    }
    if (!us673_play_book_recover_core(owner_gen)) {
        return false;
    }
    joyinside_log_info(TAG, "book recover: restarting US673 play engine");
    s_book.book_eof = false;
    s_book.underrun = false;
    s_book.prebuffering = true;
    s_book.prebuf_since = 0;
    s_book.book_skip = 0;
    s_book.book_lead_len = 0;
    s_book.book_lead_pending = true;
    return true;
}

/* 在 play_engine 中置位书后回复完成开麦标记。 */
void us673_book_ctrl_arm_followup(void)
{
    s_book.followup_mic = true;
}

/* 清除尚未消费的书后免唤醒续聊标记。 */
void us673_book_ctrl_clear_followup(void)
{
    s_book.followup_mic = false;
}

/* 播放器所有权复位时释放书流模式、预缓冲和后续开麦状态。 */
void us673_book_on_owner_reset(void)
{
    s_book.is_book = false;
    s_book.prebuffering = false;
    s_book.prebuf_since = 0;
    s_book.underrun = false;
    s_book.followup_mic = false;
}

/* 当前播放轮次结束时清除章节 EOF 锁存。 */
void us673_book_on_play_end(void)
{
    s_book.book_eof = false;
}

/* 新上行轮次开始时清除上一章节的 EOF 状态。 */
void us673_book_on_uplink_begin(void)
{
    s_book.book_eof = false;
}

/* 上行阻塞解除时清除章节 EOF 和书后开麦标记。 */
void us673_book_on_uplink_clear(void)
{
    s_book.book_eof = false;
    s_book.followup_mic = false;
}

/* TTS 播放确认到达时收尾书流状态，并返回是否需要免唤醒开麦。 */
bool us673_book_on_tts_end(bool cloud_done)
{
    s_book.book_eof = false;
    if (cloud_done && s_book.followup_mic && !s_book.is_book) {
        s_book.followup_mic = false;
        return true;
    }
    return false;
}

/* 播放排空超时时锁存书流故障，并清除章节 EOF 状态。 */
void us673_book_on_drain_timeout(void)
{
    s_book.drain_timed_out = s_book.is_book;
    s_book.book_eof = false;
}

/* OTA 接管播放器前清空全部书流生命周期和流首解析状态。 */
void us673_book_on_ota_begin(void)
{
    s_book.book_eof = false;
    s_book.underrun = false;
    s_book.is_book = false;
    s_book.prebuffering = false;
    s_book.prebuf_since = 0;
    s_book.followup_mic = false;
    s_book.book_lead_pending = false;
    s_book.book_skip = 0;
    s_book.book_lead_len = 0;
}

/* 提示音抢占前判断书流是否可恢复，并重新武装预缓冲。 */
bool us673_book_prompt_prepare(bool took_book)
{
    bool resume_book = took_book && drv_us673_book_owns_player();
    if (resume_book) {
        s_book.prebuffering = true;
        s_book.prebuf_since = 0;
        us673_play_book_prebuffer_timer_disarm();
    }
    return resume_book;
}

/* 提示音结束后对齐剩余书流数据，并恢复播放器核心状态。 */
bool us673_book_prompt_restore(bool resume_book)
{
    if (!resume_book || !s_book.is_book) {
        return false;
    }
    if (us673_play_book_ring_used() > 0) {
        book_align_prompt_resume();
    }
    us673_play_book_restore_core();
    return true;
}

/* 提示音排空后重置书流预缓冲计时起点。 */
void us673_book_prompt_drained(void)
{
    if (s_book.prebuffering) {
        s_book.prebuf_since = 0;
    }
}
