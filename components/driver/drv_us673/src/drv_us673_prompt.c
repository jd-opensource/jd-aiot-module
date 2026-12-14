/* ======================= US673 提示音播放 框架卡 ========================
 * 职责：提示音从 voice 分区读 MP3 帧，抢占播放器后分块送环，播完恢复原音源。
 *
 *   来源（入口 3）                    关键链路（本模块）                      去向（出口 3）
 * ① 上层播报 ──► drv_us673_play_prompt / play_prompt_repeat / cancel_all ─► prompt_submit ─► 抢占播放器
 * ② 播放引擎 ──► on_get / on_tts_end / engine_request ─► prompt_feed_one_chunk
 * ③ 定时轮询 ──► us673_prompt_tick ─► 阶段超时/排空收尾 ─► 恢复原音源
 *
 * [前置条件] 提示音文件在 voice 分区；抢占前旧请求已结束；OTA 期间拒绝新请求
 * 时序：submit ─► 抢占 ─► 读帧 ─► 分块送环 ─► 结束帧 ─► 排空 ─► 通知完成 ─► 恢复原音源
 * 文件职责：drv_us673_prompt.c 提示音文件与播放状态机；送环在 drv_us673_play.c
 * ===================================================================== */
#include "drv_us673.h"
#include "drv_us673_mp3.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "app_mem.h"
#include "esp_timer.h"
#include "joyinside_log.h"

/* 日志标签。 */
static const char *TAG = "us673_prompt";

/* 提示音文件所在的挂载点。 */
#define PROMPT_MOUNT_BASE                           "/v/"
/* 提示音数据缓冲区大小。 */
#define PROMPT_BUF_SIZE                             (32 * 1024)
/* 提示音完整路径的最大长度。 */
#define PROMPT_PATH_MAX                             96
/* 忙时最多排队的提示音个数。 */
#define PROMPT_DEFERRED_MAX                         4
/* 等旧播放停止确认的上限，单位毫秒。 */
#define PROMPT_STOP_WAIT_MS                         1200
/* 等首个 GET 的上限，单位毫秒。 */
#define PROMPT_START_GET_WAIT_MS                    1200
/* 等 0x020D 排空确认的上限，单位毫秒。 */
#define PROMPT_DRAIN_WAIT_MS                        10000
/* 等 GET 超时后重发播放启动命令的次数上限。 */
#define PROMPT_START_RETRY                          3
/* 首个帧头前补的静音帧个数。 */
#define PROMPT_SILENCE_FRAMES                       3
/* MP3 帧头字节数。 */
#define MP3_FRAME_HEADER_LEN                        4
/* 切换提示音阶段，并把这一阶段的超时起点重新记成现在。 */

/* 提示音当前处在哪一阶段。 */
typedef enum
{
    PST_IDLE = 0,                                   /* 空闲，没有正在处理的提示音 */
    PST_STOPPING,                                   /* 等旧播放停止确认 */
    PST_STARTING,                                   /* 等首个 GET */
    PST_FEEDING,                                    /* 正在按 GET 供数 */
    PST_DRAINING,                                   /* 等播放完成 */
} prompt_stage_t;

/* 一次提示音请求。 */
typedef struct
{
    uint32_t owner_gen;                             /* 请求所属的播放轮次编号 */
    bool took_book;                                 /* 是否加入了有声书批次 */
    uint32_t takeover_id;                           /* 所属有声书批次编号 */
    uint32_t repeat_total;                          /* 重复播放次数，0 表示只播一遍 */
    uint32_t stop_seq;                              /* 提交时的停止序号，变化表示已被上层停止 */
    char path[PROMPT_PATH_MAX];                     /* 提示音完整路径 */
} prompt_request_t;

/* 提示音模块唯一运行状态。 */
static struct
{
    uint8_t *buf;                                   /* 提示音数据缓冲区 */
    int len;                                        /* 缓冲区里的有效字节数 */
    int read;                                       /* 已经发出去的字节数 */
    SemaphoreHandle_t idle_sem;                     /* 全部请求都结束的通知 */
    SemaphoreHandle_t arb_mutex;                    /* 保护待结算计数 */
    uint32_t takeover_seq;                          /* 有声书批次序号 */
    uint32_t takeover_active;                       /* 当前有声书批次编号，0 表示没有 */
    int takeover_pending;                           /* 当前批次里还没结算的数量 */
    int pending;                                    /* 全部还没结算的数量 */
    volatile prompt_stage_t stage;                  /* 当前阶段 */
    prompt_request_t request;                       /* 正在处理的请求 */
    prompt_request_t deferred[PROMPT_DEFERRED_MAX]; /* 忙时排队等着的请求 */
    int deferred_head;                              /* 排队环的读位置 */
    int deferred_tail;                              /* 排队环的写位置 */
    int deferred_count;                             /* 排队中的请求数 */
    int start_attempts;                             /* 播放启动命令已重发次数 */
    int64_t stage_since;                            /* 当前阶段的开始时间，单位微秒 */
    uint32_t repeat_total;                          /* 本次请求要播的总遍数，0 表示只播一遍 */
    uint32_t repeat_done;                           /* 已经完整播完的遍数 */
    volatile uint32_t loop_stop_seq;                /* 上层每请求一次停止就加一 */
    bool resume_book;                               /* 结束后是否恢复有声书 */
    bool follow_feed;                               /* 结束后是否继续云端数据流 */
} s_prompt;

/* 切换提示音阶段，并把这一阶段的超时起点重新记成现在。 */
static void prompt_stage_set(prompt_stage_t stage)
{
    s_prompt.stage = stage;
    s_prompt.stage_since = esp_timer_get_time();
}

/* 查询是否还有提示音在跑。 */
bool us673_prompt_active(void)
{
    return s_prompt.stage != PST_IDLE;
}

/**
 * @brief 按 MP3 帧头算出单个帧的字节数
 * @param[in] h MP3 帧头指针
 * @return 帧字节数；帧头非法时返回 0
 */
static int prompt_mp3_frame_len(const uint8_t *h)
{
    us673_mp3_frame_t info; /* 帧头解析结果 */

    /* 帧头非法或参数查不到时没有帧长可算。 */
    if (!us673_mp3_parse(h, &info))
    {
        return 0;
    }
    return info.frame_bytes;
}

/* 把提示音文件名拼成语音分区里的绝对路径，名字里带路径分隔符的一律不收。 */
static bool prompt_name_to_path(const char *name, char *out, int out_size)
{
    /* 名字为空或带 "/" 时可能跑到别的目录，直接拒绝。 */
    if (!name || name[0] == '\0' || strchr(name, '/'))
    {
        return false;
    }

    int n = snprintf(out, out_size, PROMPT_MOUNT_BASE "%s", name); /* 拼出来的路径长度 */
    return n > 0 && n < out_size;
}

/* 把提示音文件整个读进固定缓冲区，超出缓冲区的部分不要。 */
static int prompt_read_file(const char *path)
{
    FILE *fp = fopen(path, "rb"); /* 提示音文件句柄 */

    /* 文件打不开就没法播。 */
    if (!fp)
    {
        joyinside_log_warn(TAG, "Prompt file not found: %s", path);
        return -1;
    }

    int flen = fread(s_prompt.buf, 1, PROMPT_BUF_SIZE, fp); /* 实际读到的字节数 */
    fclose(fp);

    /* 空文件按读取失败处理。 */
    if (flen <= 0)
    {
        return -1;
    }

    /* 文件比缓冲区大时只播前面一段。 */
    if (flen >= PROMPT_BUF_SIZE)
    {
        joyinside_log_warn(TAG, "Prompt %s >= %d bytes, truncated", path, PROMPT_BUF_SIZE);
    }
    return flen;
}

/* 跳过文件头里的杂项，找到第一个 MP3 同步字的位置。 */
static int prompt_find_frame_start(int flen)
{
    int fs = 0; /* 第一个候选帧头的位置 */

    while (fs < flen - 1 && !(s_prompt.buf[fs] == 0xFF && (s_prompt.buf[fs + 1] & 0xE0) == 0xE0))
    {
        fs++;
    }
    return fs;
}

/* 在首个帧头前插入同参数静音帧，返回插入后的有效长度。 */
static int prompt_insert_silence_frames(int flen, int frame_start, int frame_len)
{
    int silence_len = frame_len * PROMPT_SILENCE_FRAMES; /* 静音前导的总长度 */
    uint8_t header[MP3_FRAME_HEADER_LEN];                /* 首帧头副本，用来构造同参数静音帧 */

    memcpy(header, s_prompt.buf + frame_start, sizeof(header));
    memmove(s_prompt.buf + frame_start + silence_len, s_prompt.buf + frame_start, flen - frame_start);

    /* 每个静音帧沿用真实帧头，负载清零，解码参数才和后续帧一致。 */
    for (int i = 0; i < PROMPT_SILENCE_FRAMES; i++)
    {
        uint8_t *frame = s_prompt.buf + frame_start + i * frame_len; /* 当前要构造的静音帧地址 */
        memcpy(frame, header, sizeof(header));
        memset(frame + sizeof(header), 0, frame_len - sizeof(header));
    }
    return flen + silence_len;
}

/**
 * @brief 把提示音读进固定缓冲区，并在首个帧头前补静音帧
 * @param[in] path 提示音完整路径
 * @return 载入后的有效字节数；读取失败返回 -1
 */
static int prompt_load_file(const char *path)
{
    int flen = prompt_read_file(path); /* 读进缓冲区的文件字节数 */

    /* 文件读不出来就没有可播的数据。 */
    if (flen <= 0)
    {
        return -1;
    }

    int frame_start = prompt_find_frame_start(flen); /* 第一个候选帧头的位置 */
    int frame_len = (frame_start <= flen - MP3_FRAME_HEADER_LEN) ?
                    prompt_mp3_frame_len(s_prompt.buf + frame_start) : 0; /* 单个 MP3 帧的字节数 */

    /* 找不到合法帧头时按原样播放整段数据。 */
    if (frame_len <= 0)
    {
        return flen;
    }

    /* 补静音帧会把数据顶出缓冲区时，也按原样播放。 */
    if (flen + frame_len * PROMPT_SILENCE_FRAMES > PROMPT_BUF_SIZE)
    {
        return flen;
    }
    return prompt_insert_silence_frames(flen, frame_start, frame_len);
}

/* 把请求加入当前有声书批次，加入成功返回 true。 */
static bool prompt_takeover_join(prompt_request_t *req)
{
    xSemaphoreTake(s_prompt.arb_mutex, portMAX_DELAY);
    bool joined = s_prompt.takeover_active != 0; /* 当前是否有可加入的有声书批次 */

    /* 有批次时把请求记进这个批次。 */
    if (joined)
    {
        req->took_book = true;
        req->takeover_id = s_prompt.takeover_active;
        s_prompt.takeover_pending++;
    }
    xSemaphoreGive(s_prompt.arb_mutex);
    return joined;
}

/* 为第一个抢占书流的提示音开一个新批次，已有批次时返回 false。 */
static bool prompt_takeover_begin(prompt_request_t *req)
{
    xSemaphoreTake(s_prompt.arb_mutex, portMAX_DELAY);
    bool begun = s_prompt.takeover_active == 0; /* 现在是否还没有有声书批次 */

    /* 没有批次时开一个新的，并把当前请求记成首项。 */
    if (begun)
    {
        s_prompt.takeover_active = ++s_prompt.takeover_seq;
        req->took_book = true;
        req->takeover_id = s_prompt.takeover_active;
        s_prompt.takeover_pending = 1;
    }
    xSemaphoreGive(s_prompt.arb_mutex);
    return begun;
}

/* 抢占有声书时登记批次：已有批次就加入，播放器归书流时新开一个批次。 */
static void prompt_takeover_register(prompt_request_t *req)
{
    /* 已经在活动批次里时直接加入，不用再开新批次。 */
    if (prompt_takeover_join(req))
    {
        return;
    }

    /* 播放器现在归有声书时，本次提示音要开一个新批次。 */
    if (drv_us673_book_owns_player() && !prompt_takeover_begin(req))
    {
        (void)prompt_takeover_join(req);
    }
}

/* 结算一个提示音请求的终态，最后一个结束时叫醒等待方。 */
static void prompt_notify_done(const prompt_request_t *req)
{
    bool idle = false; /* 结算后是否已经没有未完成的请求 */

    xSemaphoreTake(s_prompt.arb_mutex, portMAX_DELAY);

    /* 本请求属于当前批次时，批次计数也要减。 */
    if (req->took_book && req->takeover_id != 0 && req->takeover_id == s_prompt.takeover_active)
    {
        /* 计数非零才减，避免重复结算把计数减成负数。 */
        if (s_prompt.takeover_pending > 0)
        {
            s_prompt.takeover_pending--;
        }

        /* 批次全部结算完就关掉这个批次。 */
        if (s_prompt.takeover_pending == 0)
        {
            s_prompt.takeover_active = 0;
        }
    }

    /* 总计数同样非零才减。 */
    if (s_prompt.pending > 0)
    {
        s_prompt.pending--;
        idle = s_prompt.pending == 0;
    }
    xSemaphoreGive(s_prompt.arb_mutex);

    /* 全部请求都结束了才给空闲通知。 */
    if (idle)
    {
        xSemaphoreGive(s_prompt.idle_sem);
    }
}

/* 未结算计数加一；从空闲变成忙时先清掉之前遗留的空闲通知。 */
static void prompt_pending_add(void)
{
    xSemaphoreTake(s_prompt.arb_mutex, portMAX_DELAY);
    bool was_idle = s_prompt.pending == 0; /* 计数加一前是否空闲 */
    s_prompt.pending++;

    /* 之前是空闲的话，信号量里可能还留着旧通知，先取掉。 */
    if (was_idle)
    {
        xSemaphoreTake(s_prompt.idle_sem, 0);
    }
    xSemaphoreGive(s_prompt.arb_mutex);
}

/* 忙时把请求追加到排队环，环满返回 false 由调用方结算。 */
static bool prompt_defer(const prompt_request_t *req)
{
    /* 排队环满了就不能再收。 */
    if (s_prompt.deferred_count >= PROMPT_DEFERRED_MAX)
    {
        joyinside_log_warn(TAG, "Prompt deferred queue full: %s", req->path);
        return false;
    }

    s_prompt.deferred[s_prompt.deferred_tail] = *req;
    s_prompt.deferred_tail = (s_prompt.deferred_tail + 1) % PROMPT_DEFERRED_MAX;
    s_prompt.deferred_count++;
    return true;
}

/* 按请求的播放轮次发中断播放控制帧，让旧播放先停。 */
static void prompt_send_stop_control(uint32_t owner_gen)
{
    cias_send_options_t options =
    {
        .owner_fixed = true,    /* 这一帧只属于指定播放轮次 */
        .owner_gen = owner_gen, /* 当前请求所属的播放轮次 */
    };

    /* 队列满时旧播放停不下来，由后续阶段超时收场。 */
    if (!cias_send(BYLE_CODEC_INTERRUPT_TTS_PLAY, DEF_FILL, 0, NULL, &options))
    {
        joyinside_log_warn(TAG, "Prompt stop control queue full: %s", s_prompt.request.path);
    }
}

/* 按当前请求的播放轮次发播放启动控制帧。 */
static void prompt_send_start_control(void)
{
    cias_send_options_t options =
    {
        .owner_fixed = true,                     /* 这一帧只属于指定播放轮次 */
        .owner_gen = s_prompt.request.owner_gen, /* 当前请求所属的播放轮次 */
    };

    /* 队列满时播放起不来，靠后续超时重发补。 */
    if (!cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL, &options))
    {
        joyinside_log_warn(TAG, "Prompt START control queue full: %s", s_prompt.request.path);
    }
}

/* 数据准备好后让播放核心交出播放器，记住本轮数据并让旧播放先停。 */
static void prompt_start_playback(const prompt_request_t *req, int len)
{
    bool resume_book = false; /* 本次是否需要恢复有声书 */

    /* 让播放核心把播放器交给提示音。 */
    if (!us673_play_prompt_prepare(req->owner_gen, req->took_book, &resume_book))
    {
        prompt_notify_done(req);
        return;
    }

    /* 这一轮需要恢复有声书时记下来，播完再恢复。 */
    if (resume_book)
    {
        s_prompt.resume_book = true;
    }

    /* 记住本轮数据，切到等停止确认的阶段。 */
    s_prompt.len = len;
    s_prompt.read = 0;
    s_prompt.request = *req;
    s_prompt.repeat_total = req->repeat_total;
    s_prompt.repeat_done = 0;
    joyinside_log_info(TAG, "Prompt play: %s (%d bytes)", req->path, len);
    prompt_stage_set(PST_STOPPING);
    prompt_send_stop_control(req->owner_gen);
}

/* 在 play_engine 里真正启动一个提示音请求。 */
static void prompt_begin(const prompt_request_t *req)
{
    /* 排队期间播放轮次已经换代，这次请求作废。 */
    if (req->owner_gen != play_owner_generation())
    {
        joyinside_log_info(TAG, "Prompt canceled before start: %s", req->path);
        prompt_notify_done(req);
        return;
    }

    /* 循环请求排队期间上层已要求停止，不再开始。 */
    if (req->repeat_total != 0U && req->stop_seq != s_prompt.loop_stop_seq)
    {
        joyinside_log_info(TAG, "Prompt loop canceled before start: %s", req->path);
        prompt_notify_done(req);
        return;
    }

    int len = prompt_load_file(req->path); /* 载入后的提示音有效长度 */

    /* 文件读不出来时结算掉本次请求。 */
    if (len <= 0)
    {
        prompt_notify_done(req);
        return;
    }

    /* 读文件期间播放轮次换代了，这次请求也作废。 */
    if (req->owner_gen != play_owner_generation())
    {
        joyinside_log_info(TAG, "Prompt canceled while loading: %s", req->path);
        prompt_notify_done(req);
        return;
    }

    prompt_start_playback(req, len);
}

/* 按先进先出取排队请求；跳过启动检查里就作废的，直到真的启动一个或队列取空。 */
static bool prompt_start_next(void)
{
    while (s_prompt.deferred_count > 0)
    {
        prompt_request_t next = s_prompt.deferred[s_prompt.deferred_head]; /* 本次取出的请求 */
        s_prompt.deferred_head = (s_prompt.deferred_head + 1) % PROMPT_DEFERRED_MAX;
        s_prompt.deferred_count--;
        prompt_begin(&next);

        /* 已经切换到跑着的阶段，说明这一个启动成功。 */
        if (s_prompt.stage != PST_IDLE)
        {
            return true;
        }
    }
    return false;
}

/* 把排队中的请求逐个结算掉，再把排队环的游标归零。 */
static void prompt_cancel_deferred(void)
{
    while (s_prompt.deferred_count > 0)
    {
        prompt_request_t req = s_prompt.deferred[s_prompt.deferred_head]; /* 本次取消的请求 */
        s_prompt.deferred_head = (s_prompt.deferred_head + 1) % PROMPT_DEFERRED_MAX;
        s_prompt.deferred_count--;
        prompt_notify_done(&req);
    }
    s_prompt.deferred_head = 0;
    s_prompt.deferred_tail = 0;
}

/* 按 US673 的一次 GET 送出一块数据，送完最后一块再发结束帧。 */
static void prompt_feed_one_chunk(void)
{
    int remain = s_prompt.len - s_prompt.read; /* 还没发出去的字节数 */

    /* 还有数据没发完时先发一块。 */
    if (remain > 0)
    {
        int send_len = remain > DRV_US673_FEED_MAX_LEN ? DRV_US673_FEED_MAX_LEN : remain; /* 本次发送的字节数 */

        /* 这一块没进队列就等下一次 GET 再发。 */
        if (!us673_play_prompt_send_chunk(s_prompt.buf + s_prompt.read, send_len))
        {
            return;
        }
        s_prompt.read += send_len;

        /* 还有剩余数据时继续等下一次 GET。 */
        if (s_prompt.read < s_prompt.len)
        {
            return;
        }
    }

    /* 数据发完了才发结束帧，发成功就进等排空阶段。 */
    if (us673_play_prompt_send_end())
    {
        prompt_stage_set(PST_DRAINING);
    }
}

/* 重复播放是否还要继续：没被停止，且还没播满请求的遍数。 */
static bool prompt_loop_should_continue(void)
{
    /* 没有重复次数或已经播满时没有下一遍。 */
    if (s_prompt.repeat_total == 0U || s_prompt.repeat_done + 1U >= s_prompt.repeat_total)
    {
        return false;
    }

    /* 上层已请求停止时不再重播。 */
    if (s_prompt.request.stop_seq != s_prompt.loop_stop_seq)
    {
        return false;
    }
    return true;
}

/* 把提示音数据从头再放一遍：US673 已确认上一遍播完，直接重发启动命令等它重新取数。 */
static void prompt_loop_restart(void)
{
    s_prompt.read = 0;
    s_prompt.start_attempts = 0;
    prompt_stage_set(PST_STARTING);
    prompt_send_start_control();
}

/* 提示音正常播完：清数据、结算通知，再启动后继或恢复被抢占的数据源。 */
static void prompt_finish_drained(void)
{
    /* 循环播放期间不结算请求，直接从头发起下一遍。 */
    if (prompt_loop_should_continue())
    {
        s_prompt.repeat_done++;
        prompt_loop_restart();
        return;
    }

    /* 重复播放结束（播满或被停止）时只记一条，避免每遍都刷日志。 */
    if (s_prompt.repeat_total != 0U)
    {
        joyinside_log_info(TAG, "Prompt repeat end: %s (%u times)",
                           s_prompt.request.path, (unsigned)(s_prompt.repeat_done + 1U));
    }

    prompt_stage_set(PST_IDLE);
    s_prompt.repeat_total = 0;
    s_prompt.repeat_done = 0;
    s_prompt.len = 0;
    s_prompt.read = 0;
    us673_play_prompt_drained();

    /* 顺序不能换：先结算通知，再启动后继。 */
    prompt_notify_done(&s_prompt.request);

    /* 没有排队的后继提示音时，才恢复被抢占的数据源。 */
    if (!prompt_start_next())
    {
        us673_play_prompt_complete(s_prompt.resume_book, s_prompt.follow_feed);
        s_prompt.resume_book = false;
        s_prompt.follow_feed = false;
    }
}

/**
 * @brief 任一阶段超时：让播放核心做恢复，结算当前请求，再尝试后继
 * @param[in] reason 超时原因，NULL 表示不打原因日志
 * @param[in] reset_ring 是否复位播放环
 * @return 无
 */
static void prompt_timeout_finish(const char *reason, bool reset_ring)
{
    us673_play_prompt_timeout(reason);
    s_prompt.len = 0;
    s_prompt.read = 0;
    s_prompt.repeat_total = 0;
    s_prompt.repeat_done = 0;
    prompt_stage_set(PST_IDLE);

    /* 超时同样先结算通知，再启动后继。 */
    prompt_notify_done(&s_prompt.request);

    /* 没有排队的后继提示音时，按失败路径恢复。 */
    if (!prompt_start_next())
    {
        us673_play_prompt_failed(s_prompt.resume_book, reset_ring);
        s_prompt.resume_book = false;
        s_prompt.follow_feed = false;
    }
}

/* 等旧播放停止确认超时：按停止超时结束本次请求。 */
static void prompt_tick_stopping(int64_t elapsed_ms)
{
    /* 停止确认迟迟不来就收场。 */
    if (elapsed_ms >= PROMPT_STOP_WAIT_MS)
    {
        prompt_timeout_finish("prompt stop confirm timeout", false);
    }
}

/* 等首个 GET 超时：先重发播放启动命令，重试次数用完就放弃。 */
static void prompt_tick_starting(int64_t elapsed_ms)
{
    /* 还没到等待上限时什么都不做。 */
    if (elapsed_ms < PROMPT_START_GET_WAIT_MS)
    {
        return;
    }

    /* 重试次数还没用完：重新计时并再发一次播放启动命令。 */
    if (++s_prompt.start_attempts < PROMPT_START_RETRY)
    {
        prompt_stage_set(PST_STARTING);
        prompt_send_start_control();
        return;
    }

    /* 重试用完了说明 US673 不接了，放弃本次提示音并复位播放环。 */
    joyinside_log_warn(TAG, "Prompt START never got GET, US673 declined; back to IDLE");
    prompt_timeout_finish(NULL, true);
}

/* 等排空确认超时：按排空超时结束本次请求。 */
static void prompt_tick_draining(int64_t elapsed_ms)
{
    /* 排空确认迟迟不来就收场。 */
    if (elapsed_ms >= PROMPT_DRAIN_WAIT_MS)
    {
        prompt_timeout_finish("prompt play-done timeout", false);
    }
}

/**
 * @brief 标记提示音批次结束后继续原来的云端数据流
 * @return 无
 */
void us673_prompt_mark_follow_feed(void)
{
    s_prompt.follow_feed = true;
}

/**
 * @brief 清掉有声书恢复和云端续播标记，和上一轮播放彻底分开
 * @return 无
 */
void us673_prompt_clear_continuation(void)
{
    s_prompt.resume_book = false;
    s_prompt.follow_feed = false;
}

/* 把请求算进未结算数再交给播放引擎；引擎收不下就把这次请求退回去。 */
static bool prompt_submit(prompt_request_t *req)
{
    /* 排队期间 OTA 又开始了，把这次请求撤掉。 */
    if (drv_us673_is_ota_running())
    {
        joyinside_log_warn(TAG, "OTA started while queuing prompt, dropped %s", req->path);
        prompt_notify_done(req);
        return false;
    }

    req->owner_gen = play_owner_generation();
    prompt_pending_add();

    /* 播放引擎队列满了就把未结算数退回去。 */
    if (!us673_play_prompt_enqueue((const uint8_t *)req, sizeof(*req)))
    {
        joyinside_log_warn(TAG, "Play prompt: engine queue full, dropped %s", req->path);
        prompt_notify_done(req);
        return false;
    }
    return true;
}

/* 从业务线程校验并提交一个提示音请求；repeat_total 非 0 表示按遍数重复播放。 */
static bool prompt_play_named(const char *name, uint32_t repeat_total)
{
    /* 驱动没运行时不接请求。 */
    if (!us673_running())
    {
        return false;
    }

    /* OTA 期间提示音一律丢弃，不打断升级。 */
    if (drv_us673_is_ota_running())
    {
        joyinside_log_warn(TAG, "OTA in progress, dropping prompt: %s", name ? name : "(null)");
        return false;
    }

    prompt_request_t req =
    {
        0
    }; /* 本次提示音请求 */

    /* 文件名不合法时拼不出路径。 */
    if (!prompt_name_to_path(name, req.path, sizeof(req.path)))
    {
        joyinside_log_warn(TAG, "Play prompt: bad name %s", name ? name : "(null)");
        return false;
    }

    /* 一次性提示音优先：上一轮铃声还在循环时，让它停在当前这一遍。 */
    if (repeat_total == 0U)
    {
        s_prompt.loop_stop_seq++;
    }

    req.repeat_total = repeat_total;
    req.stop_seq = s_prompt.loop_stop_seq;

    /* 抢占有声书时先登记批次，再交给播放引擎。 */
    prompt_takeover_register(&req);
    return prompt_submit(&req);
}

/**
 * @brief 从业务线程校验并提交一个提示音播放请求
 * @param[in] name 语音挂载点下的提示音裸文件名
 * @return true 表示请求已经进队列，false 表示状态、名字或队列容量不允许
 */
bool drv_us673_play_prompt(const char *name)
{
    return prompt_play_named(name, 0U);
}

/**
 * @brief 重复播放一个提示音，直到播满指定遍数或被 drv_us673_stop_prompt_loop 停止
 * @param[in] name 语音挂载点下的提示音裸文件名
 * @param[in] repeat_total 总共播放的遍数；0 表示只播一遍
 * @return true 表示请求已经进队列，false 表示状态、名字或队列容量不允许
 */
bool drv_us673_play_prompt_repeat(const char *name, uint32_t repeat_total)
{
    return prompt_play_named(name, repeat_total);
}

/**
 * @brief 停止当前提示音的重复播放，正在播的这一遍会自然结束
 * @return 无
 */
void drv_us673_stop_prompt_loop(void)
{
    s_prompt.loop_stop_seq++;
}

/**
 * @brief 等待本次调用之前已受理的提示音全部结束
 * @param[in] timeout_ms 最长等待时间，单位毫秒
 * @return true 表示期限内全部结束，false 表示超时或模块没准备好
 */
bool drv_us673_wait_prompts_idle(uint32_t timeout_ms)
{
    /* 驱动没运行或同步对象没建好时无法等待。 */
    if (!us673_running() || !s_prompt.arb_mutex || !s_prompt.idle_sem)
    {
        return false;
    }

    TickType_t started = xTaskGetTickCount();          /* 开始等待的节拍 */
    TickType_t timeout = pdMS_TO_TICKS(timeout_ms);    /* 允许等待的总节拍 */

    /* 反复复查未结算数，避免旧通知让本函数提前返回。 */
    for (;;)
    {
        xSemaphoreTake(s_prompt.arb_mutex, portMAX_DELAY);
        bool idle = s_prompt.pending == 0; /* 当前是否已经没有未完成的请求 */
        xSemaphoreGive(s_prompt.arb_mutex);

        /* 已经全部结束就直接返回。 */
        if (idle)
        {
            return true;
        }

        TickType_t elapsed = xTaskGetTickCount() - started; /* 已经等掉的节拍 */

        /* 等到超时或通知没来，都按超时处理。 */
        if (elapsed >= timeout || xSemaphoreTake(s_prompt.idle_sem, timeout - elapsed) != pdTRUE)
        {
            return false;
        }
    }
}

/**
 * @brief 在 play_engine 里接收序列化请求：空闲就立刻启动，忙就排队，排队环满则结算掉
 * @param[in] data 序列化后的请求数据
 * @param[in] len 请求数据长度
 * @return 无
 */
void us673_prompt_engine_request(const uint8_t *data, uint16_t len)
{
    /* 数据为空或长度不对时不是有效请求。 */
    if (!data || len != sizeof(prompt_request_t))
    {
        return;
    }

    const prompt_request_t *req = (const prompt_request_t *)data; /* 调用方发来的请求 */

    /* 空闲时直接启动。 */
    if (!us673_prompt_active())
    {
        prompt_begin(req);
    }
    /* 忙的时候排队；排不进去就把这个请求结算掉。 */
    else if (!prompt_defer(req))
    {
        prompt_notify_done(req);
    }
}

/**
 * @brief 处理 US673 的播放取数请求，推进供数阶段
 * @return true 表示事件已经由提示音流程处理，false 表示当前没有提示音
 */
bool us673_prompt_on_get(void)
{
    /* 没有提示音在跑时交给普通播放流程。 */
    if (!us673_prompt_active())
    {
        return false;
    }

    /* 第一个 GET 说明播放已经起来，进入供数阶段。 */
    if (s_prompt.stage == PST_STARTING)
    {
        prompt_stage_set(PST_FEEDING);
    }

    /* 还在等停止确认或等首个 GET 时，这次 GET 不供数。 */
    if (s_prompt.stage != PST_FEEDING)
    {
        return true;
    }

    prompt_feed_one_chunk();
    return true;
}

/**
 * @brief 处理 US673 的播放结束通知
 * @return true 表示事件已经由提示音流程处理，false 表示提示音空闲
 */
bool us673_prompt_on_tts_end(void)
{
    /* 停止确认到了：进入等首个 GET 阶段，并重发播放启动命令。 */
    if (s_prompt.stage == PST_STOPPING)
    {
        prompt_stage_set(PST_STARTING);
        s_prompt.start_attempts = 0;
        prompt_send_start_control();
        return true;
    }

    /* 完全空闲时这个通知不归提示音管。 */
    if (s_prompt.stage == PST_IDLE)
    {
        return false;
    }

    /* 只有等排空时才结算，其余阶段忽略。 */
    if (s_prompt.stage != PST_DRAINING)
    {
        return true;
    }

    prompt_finish_drained();
    return true;
}

/**
 * @brief 取消当前提示音和全部排队提示音，并清空数据与续播标记
 * @return 无
 */
void us673_prompt_cancel_all(void)
{
    /* 有正在跑的提示音时，先结算它再回到空闲。 */
    if (us673_prompt_active())
    {
        prompt_notify_done(&s_prompt.request);
        prompt_stage_set(PST_IDLE);
    }

    prompt_cancel_deferred();
    s_prompt.loop_stop_seq++;
    s_prompt.repeat_total = 0;
    s_prompt.repeat_done = 0;
    s_prompt.len = 0;
    s_prompt.read = 0;
    s_prompt.resume_book = false;
    s_prompt.follow_feed = false;
}

/**
 * @brief 周期检查提示音各阶段是否超时，超时后按对应路径恢复
 * @return 无
 *
 * 供数阶段由 GET 驱动，不看墙钟，所以只有停止、启动、排空三个阶段有超时。
 */
void us673_prompt_tick(void)
{
    /* 没有提示音在跑时不用检查。 */
    if (!us673_prompt_active())
    {
        return;
    }

    int64_t elapsed_ms = (esp_timer_get_time() - s_prompt.stage_since) / 1000; /* 当前阶段已经持续多少毫秒 */

    /* 按当前阶段各自的时间上限判断。 */
    switch (s_prompt.stage)
    {
    case PST_STOPPING:
        prompt_tick_stopping(elapsed_ms);
        break;
    case PST_STARTING:
        prompt_tick_starting(elapsed_ms);
        break;
    case PST_DRAINING:
        prompt_tick_draining(elapsed_ms);
        break;
    default:
        break;
    }
}

/**
 * @brief 初始化提示音状态、数据缓冲区、仲裁锁和空闲通知
 * @return ESP_OK 表示成功，ESP_ERR_NO_MEM 表示资源创建失败
 */
esp_err_t us673_prompt_init(void)
{
    memset(&s_prompt, 0, sizeof(s_prompt));
    s_prompt.buf = app_mem_alloc_psram(PROMPT_BUF_SIZE);
    s_prompt.arb_mutex = xSemaphoreCreateMutex();
    s_prompt.idle_sem = xSemaphoreCreateBinary();

    /* 缓冲区、仲裁锁或空闲通知有任一个没建出来，就回收已建的部分。 */
    if (!s_prompt.buf || !s_prompt.arb_mutex || !s_prompt.idle_sem)
    {
        us673_prompt_deinit();
        return ESP_ERR_NO_MEM;
    }

    app_mem_pool_register("us673_prompt_buf", s_prompt.buf, PROMPT_BUF_SIZE);
    return ESP_OK;
}

/**
 * @brief 释放提示音的同步对象和数据缓冲区；部分初始化失败后也能安全调用
 * @return 无
 */
void us673_prompt_deinit(void)
{
    /* 空闲通知建过才删。 */
    if (s_prompt.idle_sem)
    {
        vSemaphoreDelete(s_prompt.idle_sem);
        s_prompt.idle_sem = NULL;
    }

    /* 仲裁锁建过才删。 */
    if (s_prompt.arb_mutex)
    {
        vSemaphoreDelete(s_prompt.arb_mutex);
        s_prompt.arb_mutex = NULL;
    }

    /* 数据缓冲区分配过才释放。 */
    if (s_prompt.buf)
    {
        app_mem_free(s_prompt.buf);
        s_prompt.buf = NULL;
    }
}
