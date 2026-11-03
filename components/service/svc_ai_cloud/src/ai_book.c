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
#include "esp_wifi.h"                /* 获取下载健康日志所需的 RSSI */
#include "esp_http_client.h"         /* 流式下载章节 MP3 */
#include "esp_crt_bundle.h"          /* 使用 IDF 证书包校验 HTTPS */

#include "app_mem.h"
#include "app_task.h"
#include "app_task_prio.h"

#include "drv_us673.h"
#include "ai_outbound.h"
#include "ai_chat_timer.h"
#include "ai_reconnect.h"
#include "ai_ws_client.h"

/* ============================== ai_book 框架卡 ==============================
 * 职责：有声书章节播放控制——HTTPS 拉取章节 MP3 流式送入 US673，并维持云端保活
 *
 *   来源（入口 4）                关键链路（本模块）                          去向（出口 3）
 * ① 对外 API ──┬─► start / stop / abort / resume ─► 改 s_book 请求 + 唤醒 ─► 播放任务
 *              └─► on_wake / on_us673_restart / on_tts_audio / on_reply_finished
 * ② 播放任务 ────► 取请求 ─[前置条件]─► 等前导 TTS ─► 开播 ─► 下载送流 ─► 收尾
 *              下载送流：book_http_download ─► book_http_recv_cb ─► 环形缓冲 ─► 送 US673 播放
 * ③ 保活定时器 ─► book_ping_timer_cb ─► book_ping_sem ─► book_ping_task ─► 云端保活与进度上报
 * ④ HTTP 回调 ──► book_http_event（Content-Range 头）／book_http_recv_cb（数据块）
 *
 * [前置条件] 本轮被停播 / 被唤醒打断 / US673 正在重启时放弃本轮
 * 时序：请求 → 等前导 TTS（<=60s）→ 上报开播 → 分块下载 → 高水位断流、降水位 Range 续传
 *       → 下载完等排空 → 上报结束
 * 文件分段：工具 → 状态与缓冲 → 下载与等待 → 回调 → 对外 API → 任务 → 延迟初始化
 * ========================================================================== */

/* 云端保活。协议要求间隔不超过 2 秒。 */
#define BOOK_PING_INTERVAL_MS        1000
#define BOOK_PING_FAIL_MAX           3

/* 下载突发滞回：缓冲达到高水位时断开 HTTP，降到低水位后用 Range 续传。 */
#define BOOK_RING_LOW_WATER          (512 * 1024)
#define BOOK_DL_RESUME_DELAY_MS      300
#define BOOK_DL_MAX_STALL            3

/* 近空缓冲且 4 秒内下载不足 16KB 时，判定连接卡住并触发 Range 重连。 */
#define BOOK_DL_STALL_ABORT_MS       4000
#define BOOK_DL_STALL_PROGRESS_MIN   (16 * 1024)
#define BOOK_DL_STALL_LOW_WATER      (16 * 1024)

/* 前导 TTS 与播放收尾等待。 */
#define BOOK_TTS_WAIT_START_MS       5000
#define BOOK_TTS_WAIT_END_MS         60000
#define BOOK_DRAIN_WAIT_MS           ((DRV_US673_PLAY_RING_BYTES / 8192) * 1000 + 20000)
#define BOOK_WAIT_RECHECK_MS         500

/* 高水位空闲期的无消耗检测与自恢复。 */
#define BOOK_POLL_MS                 100
#define BOOK_IDLE_NODRAIN_MS         15000
#define BOOK_IDLE_RECOVER_MS         60000
#define BOOK_RECOVER_MAX             2

/* HTTPS 单次读取大小，以及正常起播需要预存的可播放时长。 */
#define BOOK_DL_READ_BUF             8192
#define BOOK_DL_TIMEOUT_MS           15000
/* 健康日志判定：缓冲量按绝对值分档，趋势按字节增量判断。 */
#define BOOK_DL_TREND_BYTES          4096
#define BOOK_DL_HEALTH_OK_BYTES      (256 * 1024)
#define BOOK_DL_HEALTH_LOW_BYTES     (96 * 1024)


#define BOOK_PREBUFFER_SECONDS       10
/* 唤醒续播回退字节数：从断点前的真实帧起头，用真实前序帧预热 MP3 解码器。 */
#define BOOK_RESUME_BACKOFF_BYTES    2048

typedef enum
{
    BOOK_IDLE = 0,                   /* 无播放任务 */
    BOOK_WAIT_TTS,                   /* 等待前导 TTS 或残留音频结束 */
    BOOK_STREAMING,                  /* 下载并播放章节正文 */
} book_state_t;

typedef struct
{
    char content_range[96];          /* Content-Range 响应头缓存。 */
} book_http_response_t;

typedef struct
{
    long pos;                        /* 当前累计下载位置 */
    int  content_len;                /* 章节总字节数 */
    int  duration_s;                 /* 章节总时长，单位秒 */
    int  last_play_pct;              /* 上次记录的播放百分比 */
} book_dl_ctx_t;

/* 一次 HTTP Range 请求用到的句柄与响应信息。 */
typedef struct
{
    esp_http_client_handle_t client; /* HTTP 客户端句柄。 */
    char *buf;                       /* 外部内存读取缓冲。 */
    int64_t clen;                    /* 响应体声明长度，单位字节。 */
    long start;                      /* 本次请求的起始偏移，单位字节。 */
    int ret;                         /* 本次下载结果，0 表示完整收到。 */
} book_http_t;

/* 下载健康日志的采样值。 */
typedef struct
{
    int64_t now_ms;                  /* 采样时间，单位毫秒。 */
    long pos;                        /* 采样时的下载位置，单位字节。 */
    int used;                        /* 采样时的待播字节数。 */
    int play_pct;                    /* 采样时的播放百分比。 */
} book_dl_health_t;

/* 本轮播放请求的快照；url/id/cid 是副本，由 book_req_release 释放。 */
typedef struct
{
    char *url;                       /* 章节音频地址副本 */
    char *id;                        /* 书籍标识副本 */
    char *cid;                       /* 章节标识副本 */
    bool include_tts;                /* 是否等待前导 TTS */
    int duration_s;                  /* 章节总时长，单位秒 */
    int start_content_len;           /* 续播章节总字节数 */
    uint32_t tts_base_seq;           /* 播放命令到达时的 TTS 帧序号 */
    long start_off;                  /* 下载起始偏移 */
} book_req_t;

/* 本轮下载过程的累计统计。 */
typedef struct
{
    book_dl_ctx_t dl;                /* 下载位置与播放进度 */
    int ret;                         /* 最近一次 Range 请求结果 */
    int stall;                       /* 连续无进展次数 */
    int attempts;                    /* Range 请求次数 */
    int drops;                       /* 断流次数 */
    int recovers;                    /* US673 自恢复次数 */
    int64_t dl_start_ms;             /* 本轮下载起始时间 */
} book_run_t;

/* 高水位空闲等待的循环状态。 */
typedef struct
{
    long idle_ref;                   /* 最近一次实际消耗时的待播字节数 */
    int64_t idle_ms;                 /* 最近一次实际消耗的时间 */
    int64_t last_warn;               /* 上次无消耗告警的时间 */
} book_idle_t;

static const char *TAG = "ai_book";  /* 日志模块标签。 */

/* 有声书播放控制上下文。 */
static struct
{
    char *id;                        /* 书籍标识。 */
    char *chapter_id;                /* 章节标识。 */
    char *url;                       /* 章节音频地址。 */
    bool include_tts;                /* 是否等待前导 TTS。 */
    int duration_s;                  /* 云端总时长，用于换算预缓冲字节数。 */

    volatile book_state_t state;     /* 当前播放状态，热路径可无锁读取。 */
    bool pending;                    /* 是否有待播放章节。 */
    volatile bool stop_req;          /* 是否请求中止当前播放。 */
    volatile bool stop_by_wake;      /* 本次中止是否由唤醒触发。 */
    volatile bool restart_req;       /* 是否需在 US673 重启后恢复。 */
    int ping_fail;                   /* 连续保活发送失败次数。 */
    int64_t start_ms;                /* 正文起播时间，用于估算进度。 */

    esp_timer_handle_t ping_timer;   /* 保活一次性定时器。 */
    SemaphoreHandle_t ping_sem;      /* 保活任务触发信号量。 */
    SemaphoreHandle_t start_sem;     /* 播放任务触发信号量。 */
    SemaphoreHandle_t lock;          /* 控制上下文互斥锁。 */
    TaskHandle_t task;               /* 播放任务句柄。 */
    bool inited;                     /* 资源是否初始化完成。 */
    volatile uint32_t tts_audio_seq; /* 已接收 TTS 音频帧序号。 */
    uint32_t pending_tts_base_seq;   /* 播放命令到达时的 TTS 帧序号。 */

    long start_off;                  /* 本轮下载起始偏移。 */
    int start_content_len;           /* 续播章节总字节数。 */
    volatile long dl_pos;            /* 当前累计下载位置。 */
    volatile long content_len;       /* 当前章节总字节数。 */
    bool dl_paused;                  /* 是否因高水位暂停下载。 */
    bool resume_pending;             /* 是否存在待恢复断点。 */
    char *resume_url;                /* 待续播章节音频地址。 */
    char *resume_id;                 /* 待续播书籍标识。 */
    char *resume_cid;                /* 待续播章节标识。 */
    long resume_off;                 /* 待续播字节偏移。 */
    int resume_content_len;          /* 待续播章节总字节数。 */
    int resume_duration_s;           /* 待续播章节总时长。 */
} s_book;

/* 重启一次性保活定时器。 */
static void book_ping_rearm(void);

/* 入口前向声明：ai_book_start 会调用文件末尾的延迟初始化。 */
static int book_lazy_init(void);
/* 任务目录：播放任务与保活任务规格，紧跟框架卡存放，避免埋到文件末尾。 */
static void book_task(void *arg);
static void book_ping_task(void *arg);

/* 播放任务规格：优先级低于 WS 客户端，避免阻塞 TLS 解密与心跳。 */
static const app_task_spec_t k_book_task_spec =
{
    .name = "book",
    .fn = book_task,
    .stack_bytes = APP_TASK_STACK_BOOK,
    .priority = APP_TASK_PRIO_BOOK,
    .core_id = APP_TASK_CORE_ANY,
    .caps = MALLOC_CAP_SPIRAM,
};

/* 保活任务规格：优先于下载任务，避免发送饥饿。 */
static const app_task_spec_t k_book_ping_task_spec =
{
    .name = "book_ping",
    .fn = book_ping_task,
    .stack_bytes = APP_TASK_STACK_BOOK_PING,
    .priority = APP_TASK_PRIO_BOOK_PING,
    .core_id = APP_TASK_CORE_ANY,
    .caps = MALLOC_CAP_SPIRAM,
};


/* 获取单调时钟毫秒值。 */
static inline int64_t book_now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* 按章节大小和时长计算预缓冲字节数。 */
static int book_prebuffer_bytes(int content_len, int duration_s)
{
    /* 元数据无效时使用驱动默认预缓冲量。 */
    if (content_len <= 0 || duration_s <= 0)
    {
        return DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES;
    }
    /* 按目标秒数换算的字节数。 */
    int64_t bytes = ((int64_t)content_len * BOOK_PREBUFFER_SECONDS + duration_s - 1) / duration_s;
    /* 计算值低于两次驱动分块时提升至最低值。 */
    if (bytes < DRV_US673_FEED_MAX_LEN * 2)
    {
        bytes = DRV_US673_FEED_MAX_LEN * 2;
    }
    /* 计算值超过环形缓冲高水位时压低至上限。 */
    else if (bytes > DRV_US673_PLAY_RING_HIGH_WATER_BYTES)
    {
        bytes = DRV_US673_PLAY_RING_HIGH_WATER_BYTES;
    }
    return (int)bytes;
}

/* 在内部内存中复制字符串。 */
static char *book_strdup(const char *s)
{
    /* 输入为空时不分配副本。 */
    if (!s)
    {
        return NULL;
    }
    size_t n = strlen(s) + 1;        /* 含结尾零字符的字节数。 */
    char *p = (char *)app_mem_alloc(n); /* 内部内存中的字符串副本。 */
    /* 分配成功时复制完整字符串。 */
    if (p)
    {
        memcpy(p, s, n);
    }
    return p;
}

/* 获取当前章节的绝对播放字节位置。 */
static long book_played_bytes_snapshot(void)
{
    /* 唤醒中止时采用已记下的续播断点。 */
    if (s_book.stop_by_wake)
    {
        return s_book.resume_off;    /* 零也是有效断点。 */
    }
    long played = s_book.dl_pos - drv_us673_pending_bytes(); /* 已下载量扣除驱动待播量。 */
    return played > 0 ? played : 0;
}

/* 唤醒有声书任务处理状态变化。 */
static void book_wake_waiter(void)
{
    /* 播放任务已创建时发送通知。 */
    if (s_book.task)
    {
        xTaskNotifyGive(s_book.task);
    }
}

/* 限次结束当前播放器所有权。 */
static bool book_force_end_owned(void)
{
    for (int attempt = 0; attempt < 3; attempt++) /* 最多尝试三次结束播放。 */
    {
        /* END 已入队，或播放器已释放时视为成功。 */
        if (drv_us673_book_force_end() || !drv_us673_book_owns_player())
        {
            return true;
        }
    }
    joyinside_log_err(TAG, "book force-end could not queue END after retries");
    return false;
}

/* 重启一次性保活定时器。 */
static void book_ping_rearm(void)
{
    esp_timer_stop(s_book.ping_timer); /* 未运行时的错误可忽略 */
    esp_timer_start_once(s_book.ping_timer, (uint64_t)BOOK_PING_INTERVAL_MS * 1000);
}

/* 在持锁状态下清除断点续播上下文。 */
static void book_resume_ctx_clear_locked(void)
{
    /* 在持锁状态下清空断点续播上下文。 */
    s_book.start_off = 0;
    s_book.start_content_len = 0;
    /* 不存在续播标记且各续播字符串均为空时无需释放。 */
    if (!s_book.resume_pending && !s_book.resume_url && !s_book.resume_id && !s_book.resume_cid)
    {
        return;
    }
    app_mem_free(s_book.resume_url);
    app_mem_free(s_book.resume_id);
    app_mem_free(s_book.resume_cid);
    s_book.resume_url = s_book.resume_id = s_book.resume_cid = NULL;
    s_book.resume_off = 0;
    s_book.resume_content_len = 0;
    s_book.resume_duration_s = 0;
    s_book.resume_pending = false;
}

/* 在持锁状态下中止当前章节并取消待播请求。 */
static void book_halt_locked(bool clear_resume)
{
    /* 取消待播请求，并按需清除续播上下文。 */
    s_book.pending = false; /* 取消尚未开始的章节 */
    if (clear_resume)
    {
        book_resume_ctx_clear_locked(); /* 显式停播使续播上下文失效 */
    }
    /* 当前章节未空闲时记下停播请求并唤醒任务。 */
    if (s_book.state != BOOK_IDLE)
    {
        /* 保留唤醒标记，只在下一轮播放开始时清除。 */
        s_book.stop_req = true;
        book_wake_waiter();
    }
}

/* 已播放字节数：下载位置扣除驱动待播量后钳制到章节范围。 */
static long book_played_bytes_at(const book_dl_ctx_t *dctx, long pending)
{
    long done = dctx->pos - pending; /* 已下载量扣除驱动待播量。 */

    /* 净播放量小于零时钳制到章节起点。 */
    if (done < 0)
    {
        return 0;
    }
    /* 净播放量超过总长度时钳制到章节终点。 */
    if (done > dctx->content_len)
    {
        return dctx->content_len;
    }
    return done;
}

/* 在锁内接收待播请求并复制本轮参数；没有待播请求时返回 false。 */
static bool book_req_take(book_req_t *req)
{
    bool go; /* 本次是否取到待播请求。 */

    xSemaphoreTake(s_book.lock, portMAX_DELAY);
    go = s_book.pending;
    if (go)
    {
        /* 清掉上一轮的中止标记，进入等待前导 TTS。 */
        s_book.pending = false;
        s_book.stop_req = false;
        s_book.stop_by_wake = false;
        s_book.restart_req = false;
        s_book.state = BOOK_WAIT_TTS;

        /* 断点偏移与续播长度取走后清零，避免下一轮误用。 */
        req->start_off = s_book.start_off;
        req->start_content_len = s_book.start_content_len;
        s_book.start_off = 0;
        s_book.start_content_len = 0;
        s_book.dl_pos = req->start_off;
        s_book.content_len = req->start_content_len;
        s_book.dl_paused = false;

        /* 复制参数副本，后面的下载循环不再持锁读取。 */
        req->url = book_strdup(s_book.url);
        req->id = book_strdup(s_book.id);
        req->cid = book_strdup(s_book.chapter_id);
        req->include_tts = s_book.include_tts;
        req->duration_s = s_book.duration_s;
        req->tts_base_seq = s_book.pending_tts_base_seq;
    }
    xSemaphoreGive(s_book.lock);
    return go;
}

/* 释放本轮请求的参数字符串副本。 */
static void book_req_release(book_req_t *req)
{
    app_mem_free(req->url);
    app_mem_free(req->id);
    app_mem_free(req->cid);
    req->url = req->id = req->cid = NULL;
}

/* 计算单调递增的播放百分比；百分比变化时返回 true。 */
static bool book_play_progress_changed(book_dl_ctx_t *dctx, long pending, int *play_pct, long *played)
{
    /* 前置条件：上下文为空或总长度无效时无法计算。 */
    if (!dctx || dctx->content_len <= 0)
    {
        return false;
    }

    long done = book_played_bytes_at(dctx, pending);            /* 本次已播放字节数。 */
    int pct = (int)((long long)done * 100 / dctx->content_len); /* 本次播放百分比。 */

    /* 缓冲重填导致估算回退时沿用上次百分比。 */
    if (pct < dctx->last_play_pct)
    {
        pct = dctx->last_play_pct;
    }
    /* 百分比没变化时不输出进度。 */
    if (pct == dctx->last_play_pct)
    {
        return false;
    }
    dctx->last_play_pct = pct;

    /* 调用方提供输出地址时写入结果。 */
    if (play_pct)
    {
        *play_pct = pct;
    }
    if (played)
    {
        *played = done;
    }
    return true;
}

/* 检测 US673 重启并限次恢复播放。 */
static bool book_recover_restart(book_dl_ctx_t *dctx, int *recovers)
{
    bool driver_pending = drv_us673_book_restart_pending(); /* 驱动是否检测到重启。 */
    bool pending = s_book.restart_req || driver_pending;    /* 任一来源是否请求恢复。 */
    /* 业务层和驱动均无重启请求时无需恢复。 */
    if (!pending)
    {
        return false;
    }
    s_book.restart_req = false;
    /* US673 重启发生在播放器接手前时由后续正常起播处理。 */
    if (!drv_us673_book_owns_player())
    {
        joyinside_log_info(TAG, "US673 restart preceded book player ownership; start body fresh");
        return false;
    }
    /* 恢复次数达到上限时请求终止本轮。 */
    if (*recovers >= BOOK_RECOVER_MAX)
    {
        joyinside_log_err(TAG, "US673 restart recovery exhausted (%d/%d)", *recovers, BOOK_RECOVER_MAX);
        s_book.stop_req = true;
        return false;
    }
    (*recovers)++;
    joyinside_log_warn(TAG, "US673 restarted, self-heal #%d: restart player & replay from head", *recovers);
    dctx->pos = 0;
    dctx->last_play_pct = -1;
    xSemaphoreTake(s_book.lock, portMAX_DELAY);
    s_book.dl_pos = 0;
    xSemaphoreGive(s_book.lock);
    /* 驱动恢复失败时终止本轮播放。 */
    if (!drv_us673_book_recover())
    {
        joyinside_log_err(TAG, "US673 restart recovery failed (%d/%d)", *recovers, BOOK_RECOVER_MAX);
        s_book.stop_req = true;
        return false;
    }
    return true;
}

/* 按两次采样之间的增量算平均下载速率，单位 KB/s。 */
static int book_dl_rate_kbps(long dpos, int64_t dt_ms, int64_t from_ms)
{
    /* 首次采样或时间没前进时无从计算。 */
    if (from_ms == 0 || dt_ms <= 0)
    {
        return 0;
    }
    return (int)((long long)dpos * 1000 / 1024 / (long long)dt_ms);
}

/* 待播缓冲变化趋势：^ 变多、v 变少、= 基本不变。 */
static const char *book_dl_buf_trend(int used, int last_used)
{
    /* 首次采样时不给趋势。 */
    if (last_used < 0)
    {
        return "-";
    }
    /* 待播量增加超过一个判定单位时记为变多。 */
    if (used > last_used + BOOK_DL_TREND_BYTES)
    {
        return "^";
    }
    /* 待播量减少超过一个判定单位时记为变少。 */
    if (used < last_used - BOOK_DL_TREND_BYTES)
    {
        return "v";
    }
    return "=";
}

/* 按绝对缓冲量评估健康度，不使用高水位占比。 */
static const char *book_dl_buf_health(int used)
{
    /* 缓冲够多时视为健康。 */
    if (used >= BOOK_DL_HEALTH_OK_BYTES)
    {
        return "ok";
    }
    /* 缓冲偏少时提示偏低。 */
    if (used >= BOOK_DL_HEALTH_LOW_BYTES)
    {
        return "low";
    }
    return "crit";
}

/* 输出一行下载健康日志：进度、速率、缓冲、信号强度。 */
static void book_dl_health_print(const book_dl_ctx_t *dctx,
                                 const book_dl_health_t *now,
                                 const book_dl_health_t *last)
{
    long dpos = now->pos - last->pos; /* 距上次采样的下载增量。 */
    /* 章节切换或续播导致位置回退时将增量归零。 */
    if (dpos < 0)
    {
        dpos = 0;
    }
    /* 本次估算的平均下载速率。 */
    int kbps = book_dl_rate_kbps(dpos, now->now_ms - last->now_ms, last->now_ms);
    /* 当前下载进度百分比。 */
    int prog = (int)((long long)now->pos * 100 / dctx->content_len);
    wifi_ap_record_t ap =
    {
        0
    }; /* 当前接入点信息。 */
    /* 当前信号强度，取不到时记为 0。 */
    int rssi = (esp_wifi_sta_get_ap_info(&ap) == 0) ? ap.rssi : 0;

    joyinside_log_info(TAG,
                       "dl %d%% play %d%% (%ld/%dKB) | %dKB/s | buf %dKB/%dKB %s%s | %ddBm",
                       prog,
                       now->play_pct,
                       now->pos / 1024,
                       dctx->content_len / 1024,
                       kbps,
                       now->used / 1024,
                       DRV_US673_PLAY_RING_HIGH_WATER_BYTES / 1024,
                       book_dl_buf_trend(now->used, last->used),
                       book_dl_buf_health(now->used),
                       rssi);
}

/* 播放百分比变化时记录下载与缓冲健康度。 */
static void book_dl_health_log(book_dl_ctx_t *dctx)
{
    static book_dl_health_t last =
    {
        .now_ms = 0,
        .pos = 0,
        .used = -1,
        .play_pct = 0,
    }; /* 上次健康日志的采样值。 */
    book_dl_health_t now =
    {
        .now_ms = book_now_ms(),
        .pos = dctx->pos,
        .used = drv_us673_pending_bytes(),
        .play_pct = 0,
    }; /* 本次健康日志的采样值。 */

    /* 播放百分比没变化时不记录健康日志。 */
    if (!book_play_progress_changed(dctx, now.used, &now.play_pct, NULL))
    {
        return;
    }
    book_dl_health_print(dctx, &now, &last);
    last = now;
}
/* 捕获 HTTP 响应中的 Content-Range 头。 */
static esp_err_t book_http_event(esp_http_client_event_t *evt)
{
    /* 事件有效、类型为响应头、上下文和键值齐全，且键为 Content-Range 时保存该值。 */
    bool is_range_header = evt && evt->event_id == HTTP_EVENT_ON_HEADER && evt->user_data &&
                           evt->header_key && evt->header_value &&
                           strcasecmp(evt->header_key, "Content-Range") == 0;
    if (is_range_header)
    {
        book_http_response_t *response = (book_http_response_t *)evt->user_data; /* 本次响应头缓存。 */
        snprintf(response->content_range, sizeof(response->content_range), "%s", evt->header_value);
    }
    return ESP_OK;
}

/* 校验 206 响应的 Content-Range，返回章节总字节数；格式不符时返回 -1。 */
static int64_t book_http_range_total(const book_http_response_t *response, long range_start, int64_t clen)
{
    char range_unit[16] =
    {
        0
    }; /* Content-Range 单位字段，只接受 bytes。 */
    long long cr_start = -1; /* Content-Range 起始字节。 */
    long long cr_end = -1;   /* Content-Range 结束字节。 */
    long long cr_total = -1; /* 章节总字节数。 */
    const char *content_range = response->content_range; /* 本次响应的 Content-Range 头。 */

    /* Content-Range 缺失、格式或单位错误、起止位置不符、长度不符时视为无效。 */
    if (content_range[0] == '\0' ||
        sscanf(content_range, "%15s %lld-%lld/%lld", range_unit, &cr_start, &cr_end, &cr_total) != 4 ||
        strcasecmp(range_unit, "bytes") != 0 || cr_start != range_start || cr_end < cr_start ||
        cr_end - cr_start + 1 != clen || cr_total <= cr_end)
    {
        return -1;
    }
    return (int64_t)cr_total;
}

/* 记录章节总长度并按元数据设置预缓冲；总长度超出 32 位范围时返回 false。 */
static bool book_store_total(book_dl_ctx_t *dctx, int64_t total)
{
    /* 响应总长度超过 32 位范围时拒绝下载。 */
    if (total > INT32_MAX)
    {
        joyinside_log_warn(TAG, "content too large (%lld), abort", (long long)total);
        return false;
    }
    dctx->content_len = (int)total;
    xSemaphoreTake(s_book.lock, portMAX_DELAY);
    s_book.content_len = dctx->content_len;
    xSemaphoreGive(s_book.lock);

    int target = book_prebuffer_bytes(dctx->content_len, dctx->duration_s); /* 预缓冲目标字节数。 */
    drv_us673_set_book_prebuffer_bytes(target);
    joyinside_log_info(TAG,
                       "prebuffer target: %dKB (~%ds audio, total=%dKB/%ds)",
                       target / 1024,
                       BOOK_PREBUFFER_SECONDS,
                       dctx->content_len / 1024,
                       dctx->duration_s);
    return true;
}

/* 校验本次响应的总长度，并在总长度未知时写进下载上下文；失败返回 false。 */
static bool book_http_apply_total(
    book_http_t *http, int status, const book_http_response_t *response, book_dl_ctx_t *dctx)
{
    int64_t response_total = http->clen; /* 含断点信息的章节总长度。 */

    /* 服务端返回 206 时校验分段范围。 */
    if (status == 206)
    {
        response_total = book_http_range_total(response, http->start, http->clen);
        /* 分段范围无效，或总长度与此前已知值冲突时结束本次下载。 */
        if (response_total < 0 || (dctx && dctx->content_len > 0 && response_total != dctx->content_len))
        {
            joyinside_log_warn(TAG,
                               "invalid Content-Range '%s' (from=%ld len=%lld), abort",
                               response->content_range,
                               http->start,
                               (long long)http->clen);
            return false;
        }
    }

    /* 下载上下文存在且总长度未知时记录响应总长度。 */
    if (dctx && dctx->content_len < 0)
    {
        return book_store_total(dctx, response_total);
    }
    return true;
}

/* 建立连接并校验响应头；返回 true 表示可以开始读响应体。 */
static bool book_http_check_response(
    book_http_t *http, const book_http_response_t *response, book_dl_ctx_t *dctx)
{
    /* HTTP 连接打开失败时结束本次下载。 */
    if (esp_http_client_open(http->client, 0) != ESP_OK)
    {
        joyinside_log_warn(TAG, "open failed (from=%ld)", http->start);
        return false;
    }
    http->clen = esp_http_client_fetch_headers(http->client);
    int status = esp_http_client_get_status_code(http->client); /* HTTP 响应状态码。 */

    /* 状态码低于 200 或达到 300 时视为请求失败。 */
    if (status < 200 || status >= 300)
    {
        joyinside_log_warn(TAG, "http status=%d (from=%ld)", status, http->start);
        return false;
    }
    /* 续传必须返回 206，避免从头响应导致位置错乱。 */
    if (http->start > 0 && status != 206)
    {
        joyinside_log_warn(TAG, "resume expected 206 but got %d, abort", status);
        return false;
    }
    /* 缺少 Content-Length 时失败。 */
    if (http->clen <= 0)
    {
        joyinside_log_warn(TAG, "no Content-Length (clen=%lld), abort", (long long)http->clen);
        return false;
    }
    return book_http_apply_total(http, status, response, dctx);
}

/* 播放队列满时记下可续传位置并释放锁，返回 -1。 */
static int book_http_feed_full(book_dl_ctx_t *dctx, int offset, int sent)
{
    /* 提供下载上下文时同步已成功入环的位置，供 Range 续传。 */
    if (dctx)
    {
        dctx->pos = (long)offset + sent;
        s_book.dl_pos = dctx->pos;
    }
    xSemaphoreGive(s_book.lock);
    joyinside_log_warn(TAG,
                       "book feed queue full at %ld, resume by Range",
                       dctx ? dctx->pos : (long)offset + sent);
    return -1;
}

/* 锁内同步本块位置和章节总长度。 */
static void book_http_commit_block(book_dl_ctx_t *dctx, int offset, int sent, int content_length)
{
    /* 没提供下载上下文时无需记录。 */
    if (!dctx)
    {
        return;
    }
    dctx->pos = (long)offset + sent;
    /* 尚未知章节总长度时用首块响应补齐。 */
    if (dctx->content_len < 0)
    {
        dctx->content_len = offset + content_length;
    }
    s_book.dl_pos = dctx->pos;
    s_book.content_len = dctx->content_len;
}

/* 把本块数据送入播放环并同步下载位置；返回 0 表示整块送完，-1 表示中止本段。 */
static int book_http_feed_block(
    book_dl_ctx_t *dctx, const unsigned char *buf, int len, int offset, int content_length)
{
    int sent = 0; /* 本块已送入驱动的字节数。 */

    xSemaphoreTake(s_book.lock, portMAX_DELAY);
    while (sent < len)
    {
        /* 收到停播请求或检测到芯片重启时中止当前数据流。 */
        if (s_book.stop_req || s_book.restart_req)
        {
            xSemaphoreGive(s_book.lock);
            return -1;
        }

        /* 本次分块字节数，不超过驱动单次送流上限。 */
        int chunk = (len - sent) > DRV_US673_FEED_MAX_LEN ? DRV_US673_FEED_MAX_LEN : (len - sent);
        /* 播放队列拥塞时该分片没进播放环：只记已入环的字节，外层按新位置 Range 重取。 */
        if (!drv_us673_play_feed_book(buf + sent, chunk))
        {
            return book_http_feed_full(dctx, offset, sent);
        }
        sent += chunk;
    }

    book_http_commit_block(dctx, offset, sent, content_length);
    xSemaphoreGive(s_book.lock);
    return 0;
}

/* 缓冲近空且长期无下载进展时判定连接卡住，返回 true 要求 Range 续传。 */
static bool book_http_stall_detected(book_dl_ctx_t *dctx)
{
    static int64_t s_prog_ms = 0; /* 最近一次有效下载进展的时间。 */
    static long s_prog_pos = 0;   /* 最近一次有效下载进展的位置。 */
    int64_t now = book_now_ms();  /* 当前卡顿检测时间。 */

    /* 下载位置回退，或累计增量达到阈值时刷新进展基线。 */
    if (dctx->pos < s_prog_pos || (dctx->pos - s_prog_pos) >= BOOK_DL_STALL_PROGRESS_MIN)
    {
        s_prog_pos = dctx->pos;
        s_prog_ms = now;
        return false;
    }
    /* 还没建立基线、未到超时，或播放缓冲不近空时继续正常下载。 */
    if (!s_prog_ms || (now - s_prog_ms) < BOOK_DL_STALL_ABORT_MS ||
        drv_us673_pending_bytes() >= BOOK_DL_STALL_LOW_WATER)
    {
        return false;
    }
    joyinside_log_warn(TAG,
                       "stall detected (buf near-empty, ~no progress %lldms), abort & resume by Range",
                       (long long)(now - s_prog_ms));
    s_prog_pos = dctx->pos;
    s_prog_ms = now;
    return true;
}

/* 将 HTTP 数据分块送入 US673，并处理背压与中止。 */
static int book_http_recv_cb(book_dl_ctx_t *dctx, unsigned char *buf, int len, int offset, int content_length)
{
    /* 前置条件：本块没能完整送入播放环时中止本次 HTTP 分段。 */
    if (book_http_feed_block(dctx, buf, len, offset, content_length) != 0)
    {
        return -1;
    }

    /* 提供下载上下文时记录健康度并执行卡顿检测。 */
    if (dctx)
    {
        book_dl_health_log(dctx);
        /* 连接卡住时中止本次请求，由外层按新位置 Range 续传。 */
        if (book_http_stall_detected(dctx))
        {
            return -1;
        }
    }

    /* 播放缓冲达到高水位时暂停当前 HTTP 请求。 */
    if (drv_us673_pending_bytes() >= DRV_US673_PLAY_RING_HIGH_WATER_BYTES)
    {
        s_book.dl_paused = true;
        return -1;
    }
    return 0;
}

/* 创建 HTTP 客户端并申请读取缓冲；失败时返回 false。 */
static bool book_http_setup(
    book_http_t *http, const char *url, long range_start, book_http_response_t *response)
{
    esp_http_client_config_t cfg =
    {
        .url = url,
        .timeout_ms = BOOK_DL_TIMEOUT_MS,
        .buffer_size = BOOK_DL_READ_BUF,
        .crt_bundle_attach = esp_crt_bundle_attach, /* 使用 IDF 证书包校验 HTTPS */
        .keep_alive_enable = false,                 /* 每个分段独立连接 */
        .event_handler = book_http_event,
        .user_data = response,
    };

    http->start = range_start;
    http->ret = -1;
    http->client = esp_http_client_init(&cfg);
    /* HTTP 客户端创建失败时结束本次下载。 */
    if (!http->client)
    {
        return false;
    }

    http->buf = (char *)app_mem_alloc_psram(BOOK_DL_READ_BUF);
    /* 读取缓冲分配失败时结束本次下载。 */
    if (!http->buf)
    {
        joyinside_log_err(TAG, "OOM read buffer");
        return false;
    }

    /* 断点偏移大于零时添加 Range 请求头。 */
    if (range_start > 0)
    {
        char range[40];
        snprintf(range, sizeof(range), "bytes=%ld-", range_start);
        esp_http_client_set_header(http->client, "Range", range);
    }
    return true;
}

/* 循环读取响应体交给回调送入播放器，返回本次下载结果。 */
static int book_http_read_body(book_http_t *http, book_dl_ctx_t *dctx)
{
    long cur = (http->start > 0) ? http->start : 0; /* 本块在章节中的起始累计位置。 */

    for (;;)
    {
        /* 前置条件：收到停播请求或芯片重启请求时结束本次下载。 */
        if (s_book.stop_req || s_book.restart_req)
        {
            return -1;
        }

        int r = esp_http_client_read(http->client, http->buf, BOOK_DL_READ_BUF); /* 本次读取的字节数。 */
        /* 读取失败时结束本次下载。 */
        if (r < 0)
        {
            return -1; /* 读取错误或超时 */
        }
        /* 连接结束时区分完整 EOF 与中途断开。 */
        if (r == 0)
        {
            return esp_http_client_is_complete_data_received(http->client) ? 0 : -1;
        }
        /* 接收回调因停止、背压或卡顿要求中止时结束本次请求。 */
        if (book_http_recv_cb(dctx, (unsigned char *)http->buf, r, (int)cur, (int)http->clen) != 0)
        {
            return -1;
        }
        cur += r;
    }
}

/* 释放 HTTP 客户端与读取缓冲。 */
static void book_http_close(book_http_t *http)
{
    app_mem_free(http->buf);
    http->buf = NULL;
    if (http->client)
    {
        esp_http_client_close(http->client);
        esp_http_client_cleanup(http->client);
        http->client = NULL;
    }
}

/* 从指定偏移下载章节数据并送入接收回调，返回本次下载结果。 */
static int book_http_download(const char *url, long range_start, book_dl_ctx_t *dctx)
{
    book_http_response_t response =
    {
        0
    }; /* 本次响应头解析结果。 */
    book_http_t http = { 0 }; /* 本次 HTTP 请求句柄与读取缓冲。 */

    /* 前置条件：客户端或读取缓冲创建失败。 */
    if (!book_http_setup(&http, url, range_start, &response))
    {
        book_http_close(&http);
        return -1;
    }

    /* 第 1 步：建立连接并校验响应头。 */
    if (book_http_check_response(&http, &response, dctx))
    {
        /* 第 2 步：循环读取响应体，交给回调送入播放器。 */
        http.ret = book_http_read_body(&http, dctx);
    }

    /* 收尾：释放 HTTP 与读取资源。 */
    book_http_close(&http);
    return http.ret;
}
/* 等待本轮首个 TTS 音频帧。 */
static bool book_wait_tts_audio(uint32_t base_seq, int timeout_ms)
{
    /* 等待本轮首个 TTS 音频或超时中止。 */
    int64_t deadline = book_now_ms() + timeout_ms;
    while (!s_book.stop_req && !s_book.restart_req && s_book.tts_audio_seq == base_seq)
    {
        /* 距 TTS 等待截止时间的毫秒数。 */
        int64_t left = deadline - book_now_ms();
        /* 等待时间耗尽时退出 TTS 等待。 */
        if (left <= 0)
        {
            break;
        }
        /* 本次任务通知等待节拍数。 */
        TickType_t ticks = pdMS_TO_TICKS((uint32_t)left);
        (void)ulTaskNotifyTake(pdTRUE, ticks > 0 ? ticks : 1);
    }
    return !s_book.stop_req && s_book.tts_audio_seq != base_seq;
}

/* 播放百分比变化时输出排空进度。 */
static void book_log_drain_progress(book_dl_ctx_t *dctx)
{
    long pending = drv_us673_pending_bytes(); /* 播放器当前待播字节数。 */
    int play_pct;                             /* 最新播放百分比。 */
    long played;                              /* 最新已播放字节数。 */

    /* 播放百分比变化时输出排空日志。 */
    if (book_play_progress_changed(dctx, pending, &play_pct, &played))
    {
        joyinside_log_info(TAG,
                           "draining play %d%% (%ldKB) | buf %ldKB",
                           play_pct,
                           played / 1024,
                           pending / 1024);
    }
}

/* 等本轮任务通知，或等到下一次复查时间。 */
static void book_wait_notify(int64_t left_ms)
{
    /* 本次等待毫秒数，最长 BOOK_WAIT_RECHECK_MS。 */
    uint32_t wait_ms = (left_ms > BOOK_WAIT_RECHECK_MS) ? BOOK_WAIT_RECHECK_MS : (uint32_t)left_ms;
    /* 本次等待节拍数。 */
    TickType_t ticks = pdMS_TO_TICKS(wait_ms);
    (void)ulTaskNotifyTake(pdTRUE, ticks > 0 ? ticks : 1);
}

/* 等待播放器空闲、超时或中止；返回 true 表示被停播请求中止。 */
static bool book_wait_inactive(int timeout_ms, book_dl_ctx_t *dctx)
{
    /* 丢弃前序轮次遗留的完成通知，避免立即返回。 */
    (void)ulTaskNotifyTake(pdTRUE, 0);
    int64_t deadline = book_now_ms() + timeout_ms; /* 本次等待的截止时间。 */

    while (!s_book.stop_req)
    {
        /* 驱动报告重启待处理时记住恢复请求。 */
        if (drv_us673_book_restart_pending())
        {
            s_book.restart_req = true;
        }
        /* 已记住重启请求时结束等待，交给下载流程恢复。 */
        if (s_book.restart_req)
        {
            break;
        }

        /* 提供下载上下文时输出排空进度。 */
        if (dctx)
        {
            book_log_drain_progress(dctx);
        }
        /* 播放器已空闲时正常结束等待。 */
        if (!drv_us673_is_playing())
        {
            return false;
        }

        /* 超时后退出等待。 */
        int64_t left = deadline - book_now_ms();
        if (left <= 0)
        {
            break;
        }
        book_wait_notify(left);
    }
    return s_book.stop_req;
}
/* 按本轮元数据算已播放秒数；元数据不全时按正文起播时间估算。 */
static int book_progress_seconds(int duration_s, int content_len, long played)
{
    /* 总时长和总字节数均有效时按字节比例计算。 */
    if (duration_s > 0 && content_len > 0)
    {
        /* 播放位置小于零时钳制到章节起点。 */
        if (played < 0)
        {
            played = 0;
        }
        /* 播放位置超过总长度时钳制到章节终点。 */
        else if (played > content_len)
        {
            played = content_len;
        }
        return (int)((long long)played * duration_s / content_len);
    }

    /* 元数据不完整时按正文起播时间估算，时钟差为负时归零。 */
    int progress = (int)((book_now_ms() - s_book.start_ms) / 1000);
    return progress > 0 ? progress : 0;
}

/* 按本轮元数据计算进度并上报停播。 */
static void book_send_stop(
    const char *id, const char *cid, int duration_s, int content_len, long played, bool finish)
{
    int progress = book_progress_seconds(duration_s, content_len, played); /* 上报的已播放秒数。 */

    joyinside_log_info(TAG,
                       "send STOP: id=%s cid=%s progress=%ds finish=%d (wake=%d)",
                       id,
                       cid,
                       progress,
                       finish,
                       s_book.stop_by_wake);
    ai_outbound_book_stop(id, cid, progress, finish);
    /* 非唤醒中止时设置"播完后重新打开麦克风"，留给本轮结束后的对话流程。 */
    if (!s_book.stop_by_wake)
    {
        drv_us673_arm_book_followup();
    }
}

/* 向保活任务投递定时信号。 */
static void book_ping_timer_cb(void *arg)
{
    /* 定时器仅投递保活信号量。 */
    (void)arg;
    /* 保活信号量已创建时投递定时事件。 */
    if (s_book.ping_sem)
    {
        xSemaphoreGive(s_book.ping_sem);
    }
}

/* 复制新章节参数；任一复制失败时释放全部副本并返回 false。 */
static bool book_params_copy(book_req_t *req, const char *id, const char *cid, const char *url)
{
    req->id = book_strdup(id);
    req->cid = book_strdup(cid);
    req->url = book_strdup(url);

    /* 任一字符串复制失败时释放全部临时副本。 */
    if (!req->id || !req->cid || !req->url)
    {
        book_req_release(req);
        return false;
    }
    return true;
}

/* 旧章节仍持有播放器时记下实际播放位置并结束占用；调用方需持有 s_book.lock。 */
static void book_end_old_playback_locked(void)
{
    /* 播放器不在有声书手里时无需处理。 */
    if (!drv_us673_book_owns_player())
    {
        return;
    }

    long played = s_book.dl_pos - drv_us673_pending_bytes(); /* 结束前的实际播放位置。 */

    /* 播放器成功释放时保存非负播放位置。 */
    if (book_force_end_owned())
    {
        s_book.dl_pos = played > 0 ? played : 0;
    }
}

/* 锁内结束旧章节并把新请求交给播放任务；返回 true 表示需要唤醒播放任务。 */
static bool book_submit_request(book_req_t *req, bool include_tts, int duration_s)
{
    bool wake = false; /* 是否需要唤醒播放任务处理旧章节中止。 */

    xSemaphoreTake(s_book.lock, portMAX_DELAY);
    /* 旧章节仍活动时请求其停止、保存播放位置并唤醒播放任务。 */
    if (s_book.state != BOOK_IDLE)
    {
        s_book.stop_req = true;
        wake = true;
        book_end_old_playback_locked();
    }

    /* 用新参数替换旧参数，字符串所有权转给 s_book。 */
    app_mem_free(s_book.id);
    app_mem_free(s_book.chapter_id);
    app_mem_free(s_book.url);
    s_book.id = req->id;
    s_book.chapter_id = req->cid;
    s_book.url = req->url;
    req->id = req->cid = req->url = NULL;
    s_book.include_tts = include_tts;
    s_book.duration_s = duration_s > 0 ? duration_s : 0;
    book_resume_ctx_clear_locked();
    s_book.pending = true;
    s_book.pending_tts_base_seq = s_book.tts_audio_seq;
    xSemaphoreGive(s_book.lock);
    return wake;
}

/**
 * @brief 原子切换参数并启动指定章节。
 * @param id 书籍标识。
 * @param chapter_id 章节标识。
 * @param audio_url 章节音频地址。
 * @param include_tts 是否包含前导 TTS。
 * @param duration_s 章节总时长，单位秒；小于等于 0 时使用驱动默认预缓冲量。
 * @return 成功返回 ESP_OK；OTA 期间返回 ESP_ERR_INVALID_STATE；参数为空返回
 *         ESP_ERR_INVALID_ARG；复制参数失败返回 ESP_ERR_NO_MEM；初始化失败返回 ESP_FAIL。
 */
esp_err_t ai_book_start(
    const char *id, const char *chapter_id, const char *audio_url, bool include_tts, int duration_s)
{
    /* 校验运行状态与播放参数。 */
    if (drv_us673_is_ota_running())
    {
        return ESP_ERR_INVALID_STATE;
    }
    /* 书籍标识、章节标识或音频地址任一为空时拒绝启动。 */
    if (!id || !chapter_id || !audio_url)
    {
        return ESP_ERR_INVALID_ARG;
    }
    /* 延迟初始化失败时拒绝启动。 */
    if (book_lazy_init() != 0)
    {
        return ESP_FAIL;
    }

    /* 第 1 步：预先复制新章节参数，确保切换过程可回滚。 */
    book_req_t req = { 0 }; /* 新章节参数副本。 */
    if (!book_params_copy(&req, id, chapter_id, audio_url))
    {
        return ESP_ERR_NO_MEM;
    }

    /* 第 2 步：锁内结束旧章节并提交新请求。 */
    bool wake = book_submit_request(&req, include_tts, duration_s); /* 是否需要唤醒播放任务。 */

    /* 收尾：唤醒播放任务并重启保活。 */
    if (wake)
    {
        book_wake_waiter();
    }
    s_book.ping_fail = 0;
    book_ping_rearm();
    xSemaphoreGive(s_book.start_sem);
    joyinside_log_info(TAG, "start: params applied atomically + play armed");
    return ESP_OK;
}

/**
 * @brief 显式停止播放并清除续播上下文。
 * @return 成功返回 ESP_OK。
 */
esp_err_t ai_book_stop(void)
{
    /* 显式停播并清除续播上下文。 */
    if (!s_book.inited)
    {
        return ESP_OK;
    }
    /* 停播后的状态快照。 */
    book_state_t st;
    /* pending_v 为待播快照，stop_req_v 为停播请求快照。 */
    bool pending_v, stop_req_v;
    xSemaphoreTake(s_book.lock, portMAX_DELAY);
    book_halt_locked(true); /* 显式停播：中止并清除续播 */
    st = s_book.state;
    pending_v = s_book.pending;
    stop_req_v = s_book.stop_req;
    xSemaphoreGive(s_book.lock);
    joyinside_log_info(TAG, "stop: state=%d pending=%d stop_req=%d", st, pending_v, stop_req_v);
    return ESP_OK;
}

/**
 * @brief 中止当前播放但保留续播上下文。
 * @return 成功返回 ESP_OK。
 */
esp_err_t ai_book_abort(void)
{
    /* 会话收尾时中止播放但保留续播上下文。 */
    if (!s_book.inited)
    {
        return ESP_OK;
    }
    /* 中止后的状态快照。 */
    book_state_t st;
    /* pending_v 为待播快照，stop_req_v 为停播请求快照。 */
    bool pending_v, stop_req_v;
    xSemaphoreTake(s_book.lock, portMAX_DELAY);
    book_halt_locked(false); /* 会话收尾：中止但保留续播上下文 */
    st = s_book.state;
    pending_v = s_book.pending;
    stop_req_v = s_book.stop_req;
    xSemaphoreGive(s_book.lock);
    joyinside_log_info(TAG, "abort: state=%d pending=%d stop_req=%d", st, pending_v, stop_req_v);
    return ESP_OK;
}

/**
 * @brief 查询是否存在待续播上下文。
 * @return 存在返回 true，否则返回 false。
 */
bool ai_book_has_resume_pending(void)
{
    /* 查询是否存在待续播上下文。 */
    if (!s_book.inited)
    {
        return false;
    }
    /* 待续播状态查询结果。 */
    bool v;
    xSemaphoreTake(s_book.lock, portMAX_DELAY);
    v = s_book.resume_pending;
    xSemaphoreGive(s_book.lock);
    return v;
}

/**
 * @brief 查询有声书是否持有正文播放器。
 * @return 已初始化且持有播放器返回 true，否则返回 false。
 */
bool ai_book_body_is_streaming(void)
{
    /* 查询正文播放器是否仍由有声书持有。 */
    return s_book.inited && drv_us673_book_owns_player();
}

/**
 * @brief 记录 TTS 音频帧并唤醒等待任务。
 */
void ai_book_on_tts_audio(void)
{
    /* 记录 TTS 帧并唤醒等待任务。 */
    if (s_book.inited)
    {
        s_book.tts_audio_seq++;
        /* 当前正在等待前导 TTS 时唤醒播放任务。 */
        if (s_book.state == BOOK_WAIT_TTS)
        {
            book_wake_waiter();
        }
    }
}

/**
 * @brief 在回复播放结束时唤醒有声书状态机。
 */
void ai_book_on_reply_finished(void)
{
    /* 回复播放结束时唤醒有声书状态机。 */
    if (s_book.inited && s_book.state != BOOK_IDLE)
    {
        book_wake_waiter();
    }
}

/**
 * @brief 记录 US673 重启并唤醒恢复流程。
 */
void ai_book_on_us673_restart(void)
{
    /* 先无条件消费驱动记下的重启事件：驱动每次重启只记一次，若这里因"书没在播"而不读，
       这条旧记录会一直留到下一次开播，被误判成本次播放中途重启，从而打断并重放一次。 */
    bool pending = drv_us673_book_restart_pending();
    /* 记录播放芯片重启并唤醒恢复流程。 */
    if (s_book.inited && s_book.state != BOOK_IDLE)
    {
        /* 驱动确认存在重启事件时记下恢复请求。 */
        if (pending)
        {
            s_book.restart_req = true;
        }
        book_wake_waiter();
    }
}

/* 在锁内保存当前章节断点，供对话结束后继续播放。 */
static void book_save_resume_locked(void)
{
    app_mem_free(s_book.resume_url);
    app_mem_free(s_book.resume_id);
    app_mem_free(s_book.resume_cid);
    s_book.resume_url = book_strdup(s_book.url);
    s_book.resume_id = book_strdup(s_book.id);
    s_book.resume_cid = book_strdup(s_book.chapter_id);
    s_book.resume_duration_s = s_book.duration_s;
    s_book.resume_content_len = (int)s_book.content_len;
    long pp = s_book.dl_pos - drv_us673_pending_bytes(); /* 扣除待播缓冲后的实际播放位置。 */
    s_book.resume_off = (pp > 0) ? pp : 0;
    s_book.resume_pending = (s_book.resume_url && s_book.resume_id && s_book.resume_cid);
}

/* 锁内把当前章节标记为被唤醒中止：有待播替换时丢掉断点，否则保存断点。 */
static void book_begin_wake_stop_locked(bool superseded)
{
    /* 在播放器环形缓冲清空前记下这是首次唤醒。 */
    s_book.stop_by_wake = true;
    s_book.stop_req = true;

    /* 待播替换请求被唤醒取消：这一章不可续播，清掉断点上下文。 */
    if (superseded)
    {
        book_resume_ctx_clear_locked();
        s_book.start_off = 0;
        s_book.start_content_len = 0;
        joyinside_log_info(TAG, "on_wake: pending replacement canceled; outgoing chapter not resumable");
        return;
    }

    /* 没有待播替换请求时保存当前章节断点。 */
    book_save_resume_locked();
    joyinside_log_info(TAG,
                       "on_wake: abort active book, resume armed off=%ld (state=%d)",
                       s_book.resume_off,
                       s_book.state);
}

/**
 * @brief 用户唤醒时中止书流并保存可续播断点。
 */
void ai_book_on_wake(void)
{
    /* 模块还没初始化时无需处理。 */
    if (!s_book.inited)
    {
        return;
    }
    bool notify = false; /* 是否需要唤醒播放任务处理中止。 */

    xSemaphoreTake(s_book.lock, portMAX_DELAY);
    bool superseded = s_book.pending; /* 是否有被新请求替换掉的待播章节。 */
    s_book.pending = false;           /* 取消待播章节，把通道交给新会话。 */

    /* 正在播放且本次唤醒还没处理过时中止当前轮。 */
    if (s_book.state != BOOK_IDLE && !s_book.stop_by_wake)
    {
        book_begin_wake_stop_locked(superseded);
        notify = true;
    }
    /* 当前已空闲时只记录，不打断。 */
    else if (s_book.state == BOOK_IDLE)
    {
        joyinside_log_info(TAG, "on_wake: no active book (state=IDLE)");
    }
    /* 本次唤醒已经中止过一轮时忽略重复唤醒。 */
    else
    {
        joyinside_log_info(TAG, "on_wake: duplicate wake ignored (state=%d)", s_book.state);
    }
    xSemaphoreGive(s_book.lock);

    /* 本次唤醒改变了播放状态时通知任务处理。 */
    if (notify)
    {
        book_wake_waiter();
    }
}

/* 锁内把保存的断点上下文转成本轮请求；返回 true 表示已装载。 */
static bool book_take_resume_locked(long *off)
{
    /* 续播标记及 URL、书籍和章节标识均有效时才转移上下文。 */
    if (!s_book.resume_pending || !s_book.resume_url || !s_book.resume_id || !s_book.resume_cid)
    {
        return false;
    }

    /* 断点上下文转成本轮参数，字符串所有权转给 s_book。 */
    app_mem_free(s_book.url);
    app_mem_free(s_book.id);
    app_mem_free(s_book.chapter_id);
    s_book.url = s_book.resume_url;
    s_book.id = s_book.resume_id;
    s_book.chapter_id = s_book.resume_cid;
    s_book.resume_url = s_book.resume_id = s_book.resume_cid = NULL;
    s_book.duration_s = s_book.resume_duration_s;
    s_book.resume_duration_s = 0;
    s_book.include_tts = false; /* 本地续播不包含云端前导 TTS */

    /* 从断点前若干字节起头：续播点落在流中间，新建的解码器首帧缺少比特储备，
       回退后可用真实前序帧预热，避免接缝处首帧发闷或露出静音。 */
    s_book.start_off = (s_book.resume_off > BOOK_RESUME_BACKOFF_BYTES)
                       ? (s_book.resume_off - BOOK_RESUME_BACKOFF_BYTES)
                       : 0;
    s_book.start_content_len = s_book.resume_content_len;
    s_book.resume_content_len = 0;
    s_book.pending = true;
    s_book.pending_tts_base_seq = s_book.tts_audio_seq;

    /* 旧播放仍未空闲时先请求它停止；唤醒后通常已空闲，这里只是兜底。 */
    if (s_book.state != BOOK_IDLE)
    {
        s_book.stop_req = true;
        book_wake_waiter();
    }
    s_book.resume_pending = false;
    *off = s_book.start_off;
    return true;
}

/**
 * @brief 从已保存断点恢复章节播放。
 * @return 成功返回 ESP_OK，OTA 运行时返回 ESP_ERR_INVALID_STATE。
 */
esp_err_t ai_book_resume(void)
{
    /* OTA 期间不允许续播。 */
    if (drv_us673_is_ota_running())
    {
        return ESP_ERR_INVALID_STATE;
    }
    /* 模块还没初始化时无需恢复。 */
    if (!s_book.inited)
    {
        return ESP_OK;
    }

    long off = 0; /* 本次续播的起始偏移，单位字节。 */
    xSemaphoreTake(s_book.lock, portMAX_DELAY);
    bool trig = book_take_resume_locked(&off); /* 是否装载了续播上下文。 */
    xSemaphoreGive(s_book.lock);

    /* 装载成功时重启保活并触发播放任务。 */
    if (trig)
    {
        s_book.ping_fail = 0;
        book_ping_rearm();
        xSemaphoreGive(s_book.start_sem);
        joyinside_log_info(TAG, "resume from off=%ld", off);
    }
    return ESP_OK;
}

/* 把播放状态切到指定值。 */
static void book_set_state(book_state_t state)
{
    xSemaphoreTake(s_book.lock, portMAX_DELAY);
    s_book.state = state;
    xSemaphoreGive(s_book.lock);
}

/* 取停播上报用的章节总字节数：本轮未知时回退到全局记录。 */
static int book_stop_content_len(const book_run_t *run)
{
    return run->dl.content_len > 0 ? run->dl.content_len : (int)s_book.content_len;
}

/* 输出本轮下载汇总：耗时、平均速率、请求与断流次数。 */
static void book_log_summary(const book_run_t *run)
{
    /* 本轮下载耗时，单位毫秒；以及按耗时算出的平均下载速率。 */
    int64_t dl_ms = book_now_ms() - run->dl_start_ms;
    int avg_kbps = (dl_ms > 0) ? (int)((long long)run->dl.pos * 1000 / 1024 / (long long)dl_ms) : 0;
    joyinside_log_info(TAG,
                       "chapter summary: %ld/%dB attempts=%d drops=%d in %lldms avg=%dKB/s ret=%d aborted=%d",
                       run->dl.pos,
                       run->dl.content_len,
                       run->attempts,
                       run->drops,
                       (long long)dl_ms,
                       avg_kbps,
                       run->ret,
                       s_book.stop_req);
}

/* 初始化本轮下载上下文：起始位置、总长度、预缓冲目标。 */
static void book_run_begin(book_run_t *run, const book_req_t *req)
{
    run->dl.pos = req->start_off;
    run->dl.content_len = req->start_content_len > 0 ? req->start_content_len : -1;
    run->dl.duration_s = req->duration_s;
    run->dl.last_play_pct = -1;

    /* 已知章节总长度时按时长设置预缓冲。 */
    if (run->dl.content_len > 0)
    {
        drv_us673_set_book_prebuffer_bytes(book_prebuffer_bytes(run->dl.content_len, req->duration_s));
    }
    run->dl_start_ms = book_now_ms();
}

/* 等待本轮前导 TTS 播完；没等到也照样播正文。 */
static void book_wait_lead_tts(const book_req_t *req)
{
    if (req->include_tts)
    {
        /* 时限内是否收到前导 TTS。 */
        bool tts_seen = book_wait_tts_audio(req->tts_base_seq, BOOK_TTS_WAIT_START_MS);
        /* 未收到前导 TTS、未停播且播放器空闲时直接播放正文。 */
        if (!tts_seen && !s_book.stop_req && !drv_us673_is_playing())
        {
            joyinside_log_warn(TAG, "includeTTS set but no lead-in TTS audio arrived, start body");
        }
    }
    book_wait_inactive(BOOK_TTS_WAIT_END_MS, NULL); /* 等待 TTS 播放结束 */
}

/* 锁内复核中止状态并提交正文流状态；返回 true 表示正文前已中止。 */
static bool book_begin_stream(void)
{
    xSemaphoreTake(s_book.lock, portMAX_DELAY);
    bool aborted = s_book.stop_req || drv_us673_wake_pending(); /* 正文开播前是否已被中止。 */

    /* 未停播且无唤醒请求时进入正文流状态。 */
    if (!aborted)
    {
        s_book.state = BOOK_STREAMING;
        s_book.start_ms = book_now_ms();
        drv_us673_uplink_block_begin();
        drv_us673_mic_stop();
        drv_us673_set_book(true);
    }
    xSemaphoreGive(s_book.lock);
    return aborted;
}

/* 退出有声书模式并把状态复位到空闲。 */
static void book_end_cycle(const book_req_t *req)
{
    drv_us673_set_book(false); /* 退出有声书模式，不再将普通 TTS 间隙视为欠载 */
    book_set_state(BOOK_IDLE); /* 锁内复位状态，保活回调随后停止 */
    joyinside_log_info(TAG, "cycle end: back to IDLE (id=%s cid=%s)", req->id, req->cid);
}

/* 正文开播前被中止：非唤醒中止时上报未完成，然后走统一收尾。 */
static void book_finish_aborted(const book_req_t *req)
{
    s_book.start_ms = book_now_ms();

    /* 唤醒中止等云端按用户意图下发播控，这里不上报。 */
    if (!s_book.stop_by_wake)
    {
        book_send_stop(
            req->id, req->cid, req->duration_s, (int)s_book.content_len, book_played_bytes_snapshot(), false);
    }
    book_end_cycle(req);
}

/* 停播中止：非唤醒中止时结束播放器并上报未完成。 */
static void book_report_abort(const book_req_t *req, int stop_len)
{
    joyinside_log_info(TAG, "aborted (by_wake=%d)", s_book.stop_by_wake);

    /* 唤醒中止等云端播控；其它中止立即结束播放器并上报。 */
    if (s_book.stop_by_wake)
    {
        return;
    }
    long played = book_played_bytes_snapshot(); /* 停播时的已播放字节位置。 */
    book_force_end_owned();
    book_send_stop(req->id, req->cid, req->duration_s, stop_len, played, false);
}

/* 下载失败：强制结束播放器并上报未完成。 */
static void book_report_download_failed(const book_req_t *req, int stop_len, int ret)
{
    joyinside_log_warn(TAG, "http download ret=%d, hard-stop US673 (not-finished)", ret);
    long played = book_played_bytes_snapshot(); /* 失败时的已播放字节位置。 */
    book_force_end_owned();
    book_send_stop(req->id, req->cid, req->duration_s, stop_len, played, false);
}

/* 暂停下载期间播放百分比变化时记录排空进度。 */
static void book_log_idle_progress(book_run_t *run, long pending)
{
    int play_pct; /* 当前播放百分比。 */
    long played;  /* 当前已播放字节数。 */

    if (book_play_progress_changed(&run->dl, pending, &play_pct, &played))
    {
        joyinside_log_info(TAG,
                           "idle(DL paused) play %d%% (%ldKB) | buf %ldKB -> drain to low %dKB",
                           play_pct,
                           played / 1024,
                           pending / 1024,
                           BOOK_RING_LOW_WATER / 1024);
    }
}

/* 无消耗超过自恢复时限时重启 US673 并从头重播；返回 true 表示停止等待。 */
static bool book_try_idle_recover(book_run_t *run, book_idle_t *idle, int64_t now)
{
    /* 已达恢复次数上限，或还没到恢复时限时继续等待。 */
    if (run->recovers >= BOOK_RECOVER_MAX || now - idle->idle_ms < BOOK_IDLE_RECOVER_MS)
    {
        return false;
    }
    run->recovers++;
    joyinside_log_warn(TAG,
                       "idle no-drain %lldms, self-heal #%d: restart US673 & replay from head",
                       (long long)(now - idle->idle_ms),
                       run->recovers);

    /* 播放器恢复成功时从头重播并重置进度。 */
    if (drv_us673_book_recover())
    {
        run->dl.pos = 0;
        run->dl.last_play_pct = -1;
        s_book.dl_pos = 0;
        idle->idle_ms = now;
        idle->last_warn = now;
        return true;
    }
    joyinside_log_err(
        TAG, "book recover failed (%d/%d): US673 unresponsive, abort round", run->recovers, BOOK_RECOVER_MAX);
    s_book.stop_req = true;
    return true;
}

/* 无消耗超过告警间隔时记录一次卡顿，避免刷屏。 */
static void book_log_idle_stall(int64_t now, long pending, book_idle_t *idle)
{
    /* 告警间隔和无消耗时长都到阈值时才记录。 */
    if (now - idle->last_warn < BOOK_IDLE_NODRAIN_MS || now - idle->idle_ms < BOOK_IDLE_NODRAIN_MS)
    {
        return;
    }
    joyinside_log_warn(TAG,
                       "idle no-drain %lldms (buf ~%ldKB held: US673 stalled or prompt busy), "
                       "keep waiting",
                       (long long)(now - idle->idle_ms),
                       (long)(pending / 1024));
    idle->last_warn = now;
}

/* 高水位空闲等待的一轮：返回 true 表示停止等待、重新 Range 请求。 */
static bool book_idle_step(book_run_t *run, book_idle_t *idle)
{
    long pending = drv_us673_pending_bytes(); /* 当前待播字节数。 */
    int64_t now = book_now_ms();              /* 当前时间，单位毫秒。 */

    /* 芯片重启且恢复成功时重置空闲基线并停止等待。 */
    if (book_recover_restart(&run->dl, &run->recovers))
    {
        idle->idle_ms = now;
        idle->last_warn = now;
        return true;
    }

    /* 待播缓冲减少时刷新最近一次实际消耗。 */
    if (pending < idle->idle_ref)
    {
        idle->idle_ref = pending;
        idle->idle_ms = now;
    }

    book_log_idle_stall(now, pending, idle);

    /* 无消耗超时且还有恢复次数时重启 US673 并从头重播。 */
    if (book_try_idle_recover(run, idle, now))
    {
        return true;
    }

    book_log_idle_progress(run, pending);
    vTaskDelay(pdMS_TO_TICKS(BOOK_POLL_MS));
    return false;
}

/* 高水位时断开 HTTP，等缓冲降到低水位后重新 Range 请求。 */
static void book_wait_low_water(book_run_t *run)
{
    s_book.dl_paused = false;
    joyinside_log_info(TAG, "buffer full, pause DL; idle until low-water %dKB", BOOK_RING_LOW_WATER / 1024);

    book_idle_t idle =
    {
        .idle_ref = drv_us673_pending_bytes(), /* 最近一次实际消耗时的待播字节数。 */
        .idle_ms = book_now_ms(),              /* 最近一次实际消耗的时间。 */
        .last_warn = 0,                        /* 上次无消耗告警的时间。 */
    };

    /* 播放器仍在消耗缓冲时继续等；自恢复次数用尽后停播并退出。 */
    while (!s_book.stop_req && drv_us673_pending_bytes() > BOOK_RING_LOW_WATER)
    {
        /* 本轮检查要求停止等待时退出循环。 */
        if (book_idle_step(run, &idle))
        {
            break;
        }
    }
}

/* 累计连续无进展次数；返回 true 表示还能继续 Range 续传。 */
static bool book_count_stall(book_run_t *run, long before)
{
    /* 分段有进展时清零连续无进展计数。 */
    if (run->dl.pos > before)
    {
        run->stall = 0;
    }
    else
    {
        run->stall++;
    }
    run->drops++;

    /* 连续无进展达到上限时放弃续传。 */
    if (run->stall >= BOOK_DL_MAX_STALL)
    {
        joyinside_log_warn(TAG,
                           "resume stalled at %ld/%d, give up (drops=%d)",
                           run->dl.pos,
                           run->dl.content_len,
                           run->drops);
        return false;
    }
    joyinside_log_warn(TAG,
                       "stream dropped at %ld/%d, resume by Range (drop#%d)",
                       run->dl.pos,
                       run->dl.content_len,
                       run->drops);
    (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(BOOK_DL_RESUME_DELAY_MS));
    return true;
}

/* 按本次分段结果决定是否继续下一个 Range 请求。 */
static bool book_segment_decide(book_run_t *run, long before)
{
    /* 本次分段正常结束：还没到章节末尾时继续 Range 续传。 */
    if (run->ret == 0)
    {
        /* 已知总长度且当前位置未到结尾时继续 Range 续传。 */
        if (run->dl.content_len > 0 && run->dl.pos < run->dl.content_len)
        {
            joyinside_log_info(
                TAG, "partial segment complete at %ld/%d, continue Range", run->dl.pos, run->dl.content_len);
            run->stall = 0;
            return true;
        }
        return false;
    }

    /* 当前位置达到已知总长度时按下载完成处理。 */
    if (run->dl.content_len > 0 && run->dl.pos >= run->dl.content_len)
    {
        run->ret = 0;
        return false;
    }

    /* 缓冲到高水位：先等降到低水位，再重新 Range 请求。 */
    if (s_book.dl_paused)
    {
        book_wait_low_water(run);
        return true;
    }
    return book_count_stall(run, before);
}

/* 记一条本次分段的下载摘要：耗时、新增字节数与平均速率。 */
static void book_log_segment(const book_run_t *run, int ret, long before, int64_t seg_t0)
{
    int64_t seg_ms = book_now_ms() - seg_t0; /* 本次分段请求耗时，单位毫秒。 */
    long seg_bytes = run->dl.pos - before;   /* 本次分段新增下载字节数。 */
    /* 本段平均下载速率，单位 KB/s；耗时为 0 时按 0 处理。 */
    int seg_kbps = (seg_ms > 0) ? (int)((long long)seg_bytes * 1000 / 1024 / (long long)seg_ms) : 0;

    joyinside_log_info(TAG,
                       "GET#%d end ret=%d +%ldB in %lldms (%dKB/s) pos=%ld/%d",
                       run->attempts,
                       ret,
                       seg_bytes,
                       (long long)seg_ms,
                       seg_kbps,
                       run->dl.pos,
                       run->dl.content_len);
}

/* 发一次 Range 请求并记录本段耗时与速率，返回本次下载结果。 */
static int book_download_segment(book_run_t *run, const char *url)
{
    long before = run->dl.pos;      /* 本次分段请求前的下载位置。 */
    int64_t seg_t0 = book_now_ms(); /* 本次分段请求起始时间。 */

    run->attempts++;
    joyinside_log_info(TAG, "GET#%d start from=%ld/%d", run->attempts, before, run->dl.content_len);
    int ret = book_http_download(url, (run->dl.pos == 0) ? 0 : run->dl.pos, &run->dl); /* 本段下载结果。 */

    book_log_segment(run, ret, before, seg_t0);
    return ret;
}

/* 每轮分段前处理芯片重启；返回 true 表示本轮下载应当结束。 */
static bool book_should_end_stream(book_run_t *run)
{
    /* 已收到停播请求时不再发起新的 Range 请求。 */
    if (s_book.stop_req)
    {
        return true;
    }

    /* 芯片重启且恢复成功时从头重播，并清零连续无进展计数。 */
    if (book_recover_restart(&run->dl, &run->recovers))
    {
        run->stall = 0;
    }
    return s_book.stop_req; /* 恢复次数用尽时会置停播请求。 */
}

/* 反复按 Range 分段下载正文，直到结束或中止。 */
static void book_stream_chapter(book_run_t *run, const char *url)
{
    /* 分段循环：每轮一次 Range 请求，由本次结果决定下一步。 */
    for (;;)
    {
        /* 前置条件：已停播或恢复后需要结束时结束下载。 */
        if (book_should_end_stream(run))
        {
            break;
        }

        long before = run->dl.pos; /* 本次请求前的下载位置。 */
        run->ret = book_download_segment(run, url);

        /* 分段结束后芯片重启且恢复成功时立即重新请求。 */
        if (book_recover_restart(&run->dl, &run->recovers))
        {
            run->stall = 0;
            continue;
        }
        /* 前置条件：分段结束后已请求停播。 */
        if (s_book.stop_req)
        {
            break;
        }
        /* 本次结果要求继续时发起下一段，否则结束下载。 */
        if (!book_segment_decide(run, before))
        {
            break;
        }
    }
}

/* 正常下载完：等 US673 排空后上报结束；返回 true 表示要从头重下。 */
static bool book_drain_and_report(book_run_t *run, const book_req_t *req, int stop_len)
{
    joyinside_log_info(TAG, "download EOF, draining US673");
    drv_us673_book_all_sent();
    book_wait_inactive(BOOK_DRAIN_WAIT_MS, &run->dl);

    /* 排空期间芯片重启且恢复成功时从头重新下载。 */
    if (book_recover_restart(&run->dl, &run->recovers))
    {
        run->ret = 0;
        return true;
    }
    /* 排空期被唤醒时由云端播控决定停播或续播，这里不上报。 */
    if (s_book.stop_by_wake)
    {
        return false;
    }

    long played = book_played_bytes_snapshot(); /* 排空结束时的已播放字节位置。 */
    bool drain_timed_out = drv_us673_book_drain_timed_out();    /* 排空是否触发看门狗超时。 */
    bool drained = !drv_us673_is_playing() && !drain_timed_out; /* 播放器是否已正常排空。 */
    /* 未正常排空或收到停播请求时强制释放播放器。 */
    if (!drained || s_book.stop_req)
    {
        joyinside_log_warn(TAG,
                           "book drain did not finish%s, force-ending player",
                           drain_timed_out ? " (watchdog timeout)" : "");
        book_force_end_owned();
    }
    book_send_stop(req->id, req->cid, req->duration_s, stop_len, played, drained && !s_book.stop_req);
    return false;
}

/* 一章结束：汇总日志后按四种情况上报；返回 true 表示要重下本章。 */
static bool book_finish_chapter(book_run_t *run, const book_req_t *req)
{
    book_log_summary(run);

    int stop_len = book_stop_content_len(run); /* 停播上报使用的章节总字节数。 */

    /* 收到停播请求时按唤醒来源执行中止上报。 */
    if (s_book.stop_req)
    {
        book_report_abort(req, stop_len);
        return false;
    }
    /* 未停播但下载失败时强制结束播放器并上报未完成。 */
    if (run->ret != 0)
    {
        book_report_download_failed(req, stop_len, run->ret);
        return false;
    }
    /* 下载成功但正文为零字节时上报未完成，避免服务端跳至下一章。 */
    if (run->dl.pos == 0)
    {
        joyinside_log_warn(TAG, "zero-byte download (empty/invalid URL), report not-finished");
        book_send_stop(
            req->id, req->cid, req->duration_s, stop_len, book_played_bytes_snapshot(), false);
        return false;
    }
    return book_drain_and_report(run, req, stop_len);
}

/* 反复下载本章正文，直到结束；排空期间芯片重启时从头重下一遍。 */
static void book_run_stream(book_run_t *run, const book_req_t *req)
{
    for (;;)
    {
        book_stream_chapter(run, req->url);
        /* 本次结束要求重下时继续下一轮，否则退出。 */
        if (!book_finish_chapter(run, req))
        {
            break;
        }
    }
}

/* 跑完一章：校验参数 → 等前导 TTS → 开播 → 下载送流 → 结束。 */
static void book_run_chapter(const book_req_t *req)
{
    joyinside_log_info(TAG,
                       "cycle start: id=%s cid=%s off=%ld inc_tts=%d",
                       req->id,
                       req->cid,
                       req->start_off,
                       req->include_tts);

    /* 取消上一轮设置的"播完后重新打开麦克风"，避免切章时错误地打开麦克风。 */
    drv_us673_clear_book_followup();

    /* 前置条件：参数副本不完整时本轮作废。 */
    if (!req->url || !req->id || !req->cid)
    {
        joyinside_log_err(TAG, "cycle start OOM/params, skip");
        book_set_state(BOOK_IDLE);
        return;
    }

    /* 每轮都重启保活，避免沿用前一轮的停止状态。 */
    book_ping_rearm();

    book_wait_lead_tts(req);

    /* 前置条件：播正文前已被停播或唤醒打断，走统一收尾后结束本轮。 */
    if (book_begin_stream())
    {
        book_finish_aborted(req);
        return;
    }

    ai_outbound_book_play(req->id, req->cid);
    joyinside_log_info(TAG, "streaming: %s", req->url);

    book_run_t run = { 0 }; /* 本轮下载过程的累计统计。 */
    book_run_begin(&run, req);
    book_run_stream(&run, req);
    book_end_cycle(req);
}

/**
 * @brief 消费播放请求并跑完一章。
 * @param arg FreeRTOS 任务参数，未使用。
 * @return 无返回值。
 */
static void book_task(void *arg)
{
    (void)arg;

    for (;;)
    {
        book_req_t req = { 0 }; /* 本轮播放请求副本。 */

        /* 等下一次播放请求。 */
        xSemaphoreTake(s_book.start_sem, portMAX_DELAY);

        /* 前置条件：请求已被停播或唤醒取消时跳过本轮。 */
        if (!book_req_take(&req))
        {
            continue;
        }

        book_run_chapter(&req);
        book_req_release(&req);
    }
}

/* 连续保活失败且 WebSocket 会话已失效时返回 true，同时累计失败次数。 */
static bool book_ping_should_stop(void)
{
    /* 重连中或 WebSocket 仍存活时继续重试，不累计失败次数。 */
    if (ai_reconnect_is_pending() || ai_ws_client_is_active())
    {
        return false;
    }
    s_book.ping_fail++;
    return s_book.ping_fail >= BOOK_PING_FAIL_MAX;
}

/* 发一次保活：成功就续下一拍，失败按链路状态决定重试还是停播。 */
static void book_ping_once(void)
{
    /* 当前没有在播也没有待播请求时停掉保活，不再发。 */
    if ((s_book.state == BOOK_IDLE || s_book.stop_req) && !s_book.pending)
    {
        joyinside_log_info(TAG,
                           "ping: skip (state=%d stop_req=%d pending=%d) — keepalive stopped",
                           s_book.state,
                           s_book.stop_req,
                           s_book.pending);
        return;
    }

    /* 本次保活发送结果。 */
    esp_err_t pr = ai_outbound_book_ping();
    /* 发送成功：清零失败计数并续下一拍。 */
    if (pr == ESP_OK)
    {
        s_book.ping_fail = 0;
        ai_chat_timer_tick(); /* 仅发送成功才刷新会话计时 */
        book_ping_rearm();    /* 安排下一次一秒保活 */
        return;
    }
    /* WebSocket 会话已经失效：停播，不再重启保活。 */
    if (book_ping_should_stop())
    {
        joyinside_log_warn(TAG, "ping failed x%d, WS session dead -> stop book", s_book.ping_fail);
        s_book.stop_req = true;
        book_wake_waiter();
        return;
    }

    joyinside_log_warn(TAG,
                       "ping failed (pr=%d, fail=%d, reconnecting=%d active=%d) — re-arm and retry",
                       pr,
                       s_book.ping_fail,
                       ai_reconnect_is_pending(),
                       ai_ws_client_is_active());
    book_ping_rearm(); /* 成功、瞬态失败或重连中均继续保活 */
}

/* 串行发送有声书保活并处理链路失效。 */
static void book_ping_task(void *arg)
{
    (void)arg;

    for (;;)
    {
        /* 等下一次保活触发；取信号失败时继续等。 */
        if (xSemaphoreTake(s_book.ping_sem, portMAX_DELAY) != pdTRUE)
        {
            continue;
        }
        book_ping_once();
    }
}

/* 创建互斥锁、信号量与保活定时器；失败时返回 -1。 */
static int book_create_sync_objects(void)
{
    s_book.lock = xSemaphoreCreateMutex();
    s_book.start_sem = xSemaphoreCreateBinary();
    s_book.ping_sem = xSemaphoreCreateBinary();
    esp_timer_create_args_t ping_args =
    {
        .callback = book_ping_timer_cb,
        .name = "book_ping",
    }; /* 保活定时器创建参数。 */

    /* 任一同步对象或定时器创建失败时初始化失败。 */
    if (!s_book.lock || !s_book.start_sem || !s_book.ping_sem ||
        esp_timer_create(&ping_args, &s_book.ping_timer) != ESP_OK)
    {
        joyinside_log_err(TAG, "lazy init failed");
        return -1;
    }
    return 0;
}

/* 创建播放任务和保活任务；失败时返回 -1。 */
static int book_create_tasks(void)
{
    /* 播放任务创建失败或没返回任务句柄时初始化失败。 */
    if (app_task_create(&k_book_task_spec, NULL, &s_book.task) != ESP_OK || !s_book.task)
    {
        joyinside_log_err(TAG, "create task failed");
        return -1;
    }
    /* 保活任务创建失败时初始化失败。 */
    if (app_task_create(&k_book_ping_task_spec, NULL, NULL) != ESP_OK)
    {
        joyinside_log_err(TAG, "create ping task failed");
        return -1;
    }
    return 0;
}

/* 延迟创建有声书同步对象、定时器和任务。 */
static int book_lazy_init(void)
{
    /* 已初始化时直接返回。 */
    if (s_book.inited)
    {
        return 0;
    }

    /* 第 1 步：同步对象与保活定时器。 */
    if (book_create_sync_objects() != 0)
    {
        return -1;
    }
    /* 第 2 步：播放任务与保活任务。 */
    if (book_create_tasks() != 0)
    {
        return -1;
    }

    s_book.inited = true;
    joyinside_log_info(TAG, "lazy init OK: book+ping tasks + ping timer ready");
    return 0;
}
