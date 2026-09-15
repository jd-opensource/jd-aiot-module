/*
 * 有声书播放控制器：通过 HTTPS 拉取章节 MP3 并送入 US673 播放通道，
 * 使用独立定时器和任务维持云端保活。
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
#include "esp_wifi.h"        /* 获取下载健康日志所需的 RSSI */
#include "esp_http_client.h" /* 流式下载章节 MP3 */
#include "esp_crt_bundle.h"  /* 使用 IDF 证书包校验 HTTPS */

#include "app_mem.h"
#include "app_task.h"
#include "app_task_prio.h"

#include "drv_us673.h"
#include "ai_outbound.h"
#include "ai_chat_timer.h"
#include "ai_reconnect.h"
#include "ai_ws_client.h"

static const char *TAG = "ai_book"; /* 日志模块标签。 */

/* 云端保活。协议要求间隔不超过 2 秒。 */
#define BOOK_PING_INTERVAL_MS 1000
#define BOOK_PING_FAIL_MAX 3

/* 下载突发滞回：缓冲达到高水位时断开 HTTP，降到低水位后用 Range 续传。 */
#define BOOK_RING_LOW_WATER (512 * 1024)
#define BOOK_DL_RESUME_DELAY_MS 300
#define BOOK_DL_MAX_STALL 3

/* 近空缓冲且 4 秒内下载不足 16KB 时，判定连接卡住并触发 Range 重连。 */
#define BOOK_DL_STALL_ABORT_MS 4000
#define BOOK_DL_STALL_PROGRESS_MIN (16 * 1024)
#define BOOK_DL_STALL_LOW_WATER (16 * 1024)

/* 前导 TTS 与播放收尾等待。 */
#define BOOK_TTS_WAIT_START_MS 5000
#define BOOK_TTS_WAIT_END_MS 60000
#define BOOK_DRAIN_WAIT_MS ((DRV_US673_PLAY_RING_BYTES / 8192) * 1000 + 20000)
#define BOOK_WAIT_RECHECK_MS 500

/* 高水位空闲期的无消耗检测与自恢复。 */
#define BOOK_POLL_MS 100
#define BOOK_IDLE_NODRAIN_MS 15000
#define BOOK_IDLE_RECOVER_MS 60000
#define BOOK_RECOVER_MAX 2

/* HTTPS 单次读取大小，以及正常起播需要预存的可播放时长。 */
#define BOOK_DL_READ_BUF 8192
#define BOOK_PREBUFFER_SECONDS 10

typedef enum
{
    BOOK_IDLE = 0,  /* 无播放任务 */
    BOOK_WAIT_TTS,  /* 等待前导 TTS 或残留音频结束 */
    BOOK_STREAMING, /* 下载并播放章节正文 */
} book_state_t;

/* 有声书播放控制上下文。 */
static struct
{
    char *id;         /* 书籍标识。 */
    char *chapter_id; /* 章节标识。 */
    char *url;        /* 章节音频地址。 */
    bool include_tts; /* 是否等待前导 TTS。 */
    int duration_s;   /* 云端总时长，用于换算预缓冲字节数。 */

    volatile book_state_t state; /* 当前播放状态，热路径可无锁读取。 */
    bool pending;                /* 是否有待播放章节。 */
    volatile bool stop_req;      /* 是否请求中止当前播放。 */
    volatile bool stop_by_wake;  /* 本次中止是否由唤醒触发。 */
    volatile bool restart_req;   /* 是否需在 US673 重启后恢复。 */
    int ping_fail;               /* 连续保活发送失败次数。 */
    int64_t start_ms;            /* 正文起播时间，用于估算进度。 */

    esp_timer_handle_t ping_timer; /* 保活一次性定时器。 */
    SemaphoreHandle_t ping_sem;    /* 保活任务触发信号量。 */
    SemaphoreHandle_t start_sem;   /* 播放任务触发信号量。 */
    SemaphoreHandle_t lock;        /* 控制上下文互斥锁。 */
    TaskHandle_t task;             /* 播放任务句柄。 */
    bool inited;                   /* 资源是否初始化完成。 */
    volatile uint32_t tts_audio_seq; /* 已接收 TTS 音频帧序号。 */
    uint32_t pending_tts_base_seq;   /* 播放命令到达时的 TTS 帧序号。 */

    long start_off;            /* 本轮下载起始偏移。 */
    int start_content_len;     /* 续播章节总字节数。 */
    volatile long dl_pos;      /* 当前累计下载位置。 */
    volatile long content_len; /* 当前章节总字节数。 */
    bool dl_paused;            /* 是否因高水位暂停下载。 */
    bool resume_pending;       /* 是否存在待恢复断点。 */
    char *resume_url;          /* 待续播章节音频地址。 */
    char *resume_id;           /* 待续播书籍标识。 */
    char *resume_cid;          /* 待续播章节标识。 */
    long resume_off;           /* 待续播字节偏移。 */
    int resume_content_len;    /* 待续播章节总字节数。 */
    int resume_duration_s;     /* 待续播章节总时长。 */
} _b;

/**
 * @brief 重启一次性保活定时器。
 * @return 无返回值。
 */
static void book_ping_rearm(void);

/**
 * @brief 获取单调时钟毫秒值。
 * @return 当前单调时钟毫秒值。
 */
static inline int64_t book_now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/**
 * @brief 按章节大小和时长计算预缓冲字节数。
 * @param content_len 章节总字节数。
 * @param duration_s 章节总时长，单位秒。
 * @return 约束在驱动范围内的预缓冲字节数。
 */
static int book_prebuffer_bytes(int content_len, int duration_s)
{
    /* 元数据无效时使用驱动默认预缓冲量。 */
    if (content_len <= 0 || duration_s <= 0)
    {
        return DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES;
    }
    int64_t bytes = ((int64_t)content_len * BOOK_PREBUFFER_SECONDS + duration_s - 1) / duration_s; /* 按目标秒数换算的字节数。 */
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

/**
 * @brief 在内部内存中复制字符串。
 * @param s 待复制字符串。
 * @return 成功返回副本地址，参数为空或分配失败返回 NULL。
 */
static char *book_strdup(const char *s)
{
    /* 输入为空时不分配副本。 */
    if (!s)
    {
        return NULL;
    }
    size_t n = strlen(s) + 1;                  /* 含结尾零字符的字节数。 */
    char *p = (char *)app_mem_alloc(n);        /* 内部内存中的字符串副本。 */
    /* 分配成功时复制完整字符串。 */
    if (p)
    {
        memcpy(p, s, n);
    }
    return p;
}

/**
 * @brief 唤醒有声书任务处理状态变化。
 * @return 无返回值。
 */
static void book_wake_waiter(void)
{
    /* 播放任务已创建时发送通知。 */
    if (_b.task)
    {
        xTaskNotifyGive(_b.task);
    }
}

/**
 * @brief 限次结束当前播放器所有权。
 * @return 已结束或已不持有播放器时返回 true，否则返回 false。
 */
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

/**
 * @brief 获取当前章节的绝对播放字节位置。
 * @return 已播放字节位置，最小为零。
 */
static long book_played_bytes_snapshot(void)
{
    /* 唤醒中止时采用已锁存的续播断点。 */
    if (_b.stop_by_wake)
    {
        return _b.resume_off; /* 零也是有效断点。 */
    }
    long played = _b.dl_pos - drv_us673_pending_bytes(); /* 已下载量扣除驱动待播量。 */
    return played > 0 ? played : 0;
}

/**
 * @brief 按本轮元数据计算进度并上报停播。
 * @param id 书籍标识。
 * @param cid 章节标识。
 * @param duration_s 章节总时长，单位秒。
 * @param content_len 章节总字节数。
 * @param played 已播放字节数。
 * @param finish 是否完整播放结束。
 * @return 无返回值。
 */
static void book_send_stop(const char *id, const char *cid, int duration_s, int content_len, long played, bool finish)
{
    int progress; /* 上报的已播放秒数。 */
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
        progress = (int)((long long)played * duration_s / content_len);
    }
    /* 元数据不完整时按正文起播时间估算。 */
    else
    {
        progress = (int)((book_now_ms() - _b.start_ms) / 1000);
        /* 时钟差为负时将进度钳制为零。 */
        if (progress < 0)
        {
            progress = 0;
        }
    }
    joyinside_log_info(
        TAG, "send STOP: id=%s cid=%s progress=%ds finish=%d (wake=%d)", id, cid, progress, finish, _b.stop_by_wake);
    ai_outbound_book_stop(id, cid, progress, finish);
    /* 非唤醒中止时武装播放结束后的开麦动作。 */
    if (!_b.stop_by_wake)
    {
        drv_us673_arm_book_followup();
    }
}

typedef struct
{
    char content_range[96]; /* Content-Range 响应头缓存。 */
} book_http_response_t;

/**
 * @brief 捕获 HTTP 响应中的 Content-Range 头。
 * @param evt HTTP 客户端事件。
 * @return 始终返回 ESP_OK。
 */
static esp_err_t book_http_event(esp_http_client_event_t *evt)
{
    /* 事件有效、类型为响应头、上下文和键值齐全，且键为 Content-Range 时保存该值。 */
    if (evt && evt->event_id == HTTP_EVENT_ON_HEADER && evt->user_data && evt->header_key && evt->header_value &&
        strcasecmp(evt->header_key, "Content-Range") == 0)
    {
        book_http_response_t *response = (book_http_response_t *)evt->user_data; /* 本次响应头缓存。 */
        snprintf(response->content_range, sizeof(response->content_range), "%s", evt->header_value);
    }
    return ESP_OK;
}

typedef struct
{
    long pos;         /* 当前累计下载位置。 */
    int content_len;  /* 章节总字节数。 */
    int duration_s;   /* 章节总时长，单位秒。 */
    int last_play_pct; /* 上次记录的播放百分比。 */
} book_dl_ctx_t;

/**
 * @brief 计算单调递增的播放百分比。
 * @param dctx 下载上下文。
 * @param pending 驱动中待播放字节数。
 * @param play_pct 输出播放百分比，可为 NULL。
 * @param played 输出已播放字节数，可为 NULL。
 * @return 百分比变化返回 true，否则返回 false。
 */
static bool book_play_progress_changed(book_dl_ctx_t *dctx, long pending, int *play_pct, long *played)
{
    /* 上下文为空或总长度无效时无法计算。 */
    if (!dctx || dctx->content_len <= 0)
    {
        return false;
    }
    long done = dctx->pos - pending; /* 已下载量扣除驱动待播量。 */
    /* 净播放量小于零时钳制到起点。 */
    if (done < 0)
    {
        done = 0;
    }
    /* 净播放量超过总长度时钳制到终点。 */
    else if (done > dctx->content_len)
    {
        done = dctx->content_len;
    }
    int pct = (int)((long long)done * 100 / dctx->content_len); /* 本次播放百分比。 */
    /* 缓冲重填导致估算回退时沿用上次百分比。 */
    if (pct < dctx->last_play_pct)
    {
        pct = dctx->last_play_pct;
    }
    /* 百分比未变化时不输出进度。 */
    if (pct == dctx->last_play_pct)
    {
        return false;
    }
    dctx->last_play_pct = pct;
    /* 调用方提供百分比输出地址时写入结果。 */
    if (play_pct)
    {
        *play_pct = pct;
    }
    /* 调用方提供播放量输出地址时写入结果。 */
    if (played)
    {
        *played = done;
    }
    return true;
}

/**
 * @brief 检测 US673 重启并限次恢复播放。
 * @param dctx 下载上下文。
 * @param recovers 已执行的恢复次数。
 * @return 已完成恢复返回 true，否则返回 false。
 */
static bool book_recover_restart(book_dl_ctx_t *dctx, int *recovers)
{
    bool driver_pending = drv_us673_book_restart_pending(); /* 驱动是否检测到重启。 */
    bool pending = _b.restart_req || driver_pending;         /* 任一来源是否请求恢复。 */
    /* 业务层和驱动均无重启请求时无需恢复。 */
    if (!pending)
    {
        return false;
    }
    _b.restart_req = false;
    /* US673 重启发生在播放器接管前时由后续正常起播处理。 */
    if (!drv_us673_book_owns_player())
    {
        joyinside_log_info(TAG, "US673 restart preceded book player ownership; start body fresh");
        return false;
    }
    /* 恢复次数达到上限时请求终止本轮。 */
    if (*recovers >= BOOK_RECOVER_MAX)
    {
        joyinside_log_err(TAG, "US673 restart recovery exhausted (%d/%d)", *recovers, BOOK_RECOVER_MAX);
        _b.stop_req = true;
        return false;
    }
    (*recovers)++;
    joyinside_log_warn(TAG, "US673 restarted, self-heal #%d: restart player & replay from head", *recovers);
    dctx->pos = 0;
    dctx->last_play_pct = -1;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    _b.dl_pos = 0;
    xSemaphoreGive(_b.lock);
    /* 驱动恢复失败时终止本轮播放。 */
    if (!drv_us673_book_recover())
    {
        joyinside_log_err(TAG, "US673 restart recovery failed (%d/%d)", *recovers, BOOK_RECOVER_MAX);
        _b.stop_req = true;
        return false;
    }
    return true;
}

/**
 * @brief 播放百分比变化时记录下载与缓冲健康度。
 * @param dctx 下载上下文。
 * @return 无返回值。
 */
static void book_dl_health_log(book_dl_ctx_t *dctx)
{
    static int64_t last_ms = 0; /* 上次健康日志时间。 */
    static long last_pos = 0;   /* 上次健康日志下载位置。 */
    static int last_used = -1;  /* 上次健康日志待播字节数。 */
    int64_t now = book_now_ms(); /* 当前单调时钟毫秒值。 */
    int used = drv_us673_pending_bytes(); /* 当前待播字节数。 */
    int play_prog; /* 当前播放百分比。 */
    /* 播放百分比未变化时不记录健康日志。 */
    if (!book_play_progress_changed(dctx, used, &play_prog, NULL))
    {
        return;
    }

    int64_t dt = now - last_ms;       /* 距上次日志的毫秒数。 */
    long dpos = dctx->pos - last_pos; /* 距上次日志的下载增量。 */
    /* 章节切换或续播导致位置回退时将增量归零。 */
    if (dpos < 0)
    {
        dpos = 0;
    }
    /* 估算的平均下载速率。 */
    int kbps = (last_ms != 0 && dt > 0) ? (int)((long long)dpos * 1000 / 1024 / (long long)dt) : 0;
    const char *trend = (last_used < 0) ? "-" : (used > last_used + 4096 ? "^" : (used < last_used - 4096 ? "v" : "="));
    /* 按绝对缓冲量评估健康度，不使用高水位占比。 */
    const char *health = (used >= 256 * 1024) ? "ok" : (used >= 96 * 1024 ? "low" : "crit");
    /* 当前下载进度百分比。 */
    int prog = (int)((long long)dctx->pos * 100 / dctx->content_len);
    /* 当前接入点信息。 */
    wifi_ap_record_t ap =
    {
        0
    }; /* 当前接入点信息。 */
    int rssi = (esp_wifi_sta_get_ap_info(&ap) == 0) ? ap.rssi : 0;

    last_ms = now;
    last_pos = dctx->pos;
    last_used = used;
    joyinside_log_info(TAG,
                       "dl %d%% play %d%% (%ld/%dKB) | %dKB/s | buf %dKB/%dKB %s%s | %ddBm",
                       prog,
                       play_prog,
                       dctx->pos / 1024,
                       dctx->content_len / 1024,
                       kbps,
                       used / 1024,
                       DRV_US673_PLAY_RING_HIGH_WATER_BYTES / 1024,
                       trend,
                       health,
                       rssi);
}

/**
 * @brief 将 HTTP 数据分块送入 US673，并处理背压与中止。
 * @param dctx 下载上下文，可为 NULL。
 * @param buf 本次接收数据。
 * @param len 本次数据字节数。
 * @param offset 本次数据在章节中的起始偏移。
 * @param content_length 当前响应体字节数。
 * @return 成功返回 0，需要中止当前请求返回 -1。
 */
static int book_http_recv_cb(book_dl_ctx_t *dctx, unsigned char *buf, int len, int offset, int content_length)
{
    int sent = 0; /* 本次已送入驱动的字节数。 */
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    while (sent < len)
    {
        /* 收到停播请求或检测到芯片重启时中止当前数据流。 */
        if (_b.stop_req || _b.restart_req)
        {
            xSemaphoreGive(_b.lock);
            return -1; /* 唤醒、停播或 US673 重启时中止流 */
        }
        int chunk = (len - sent) > DRV_US673_FEED_MAX_LEN ? DRV_US673_FEED_MAX_LEN : (len - sent); /* 本次送入驱动的分块字节数。 */
        drv_us673_play_feed_book(buf + sent, chunk); /* 加锁顺序：book -> driver */
        sent += chunk;
    }
    /* 提供下载上下文时同步本块位置和章节总长度。 */
    if (dctx)
    {
        dctx->pos = (long)offset + len; /* offset 为本块起始累计位置，Range 从此续传 */
        /* 尚未知章节总长度时用首块响应补齐。 */
        if (dctx->content_len < 0)
        {
            dctx->content_len = offset + content_length; /* 首块确定真实总长度 */
        }
        _b.dl_pos = dctx->pos;
        _b.content_len = dctx->content_len;
    }
    xSemaphoreGive(_b.lock);
    /* 提供下载上下文时记录健康度并执行卡顿检测。 */
    if (dctx)
    {
        book_dl_health_log(dctx);

        /* 缓冲将空且长期无进展时中止，由外层 Range 续传。 */
        /* 卡顿基线跨请求和章节保留，在位置回退、达到进展阈值或触发超时时刷新。 */
        static int64_t s_prog_ms = 0; /* 最近一次有效下载进展的时间。 */
        static long s_prog_pos = 0;   /* 最近一次有效下载进展的位置。 */
        int64_t now = book_now_ms();  /* 当前卡顿检测时间。 */
        /* 下载位置回退，或累计增量达到阈值时刷新进展基线。 */
        if (dctx->pos < s_prog_pos || (dctx->pos - s_prog_pos) >= BOOK_DL_STALL_PROGRESS_MIN)
        {
            s_prog_pos = dctx->pos; /* 有实际进展或回退时刷新基线 */
            s_prog_ms = now;
        }
        /* 已建立基线、超时未达进展阈值且播放缓冲近空时触发续传。 */
        else if (s_prog_ms && (now - s_prog_ms) >= BOOK_DL_STALL_ABORT_MS &&
                 drv_us673_pending_bytes() < BOOK_DL_STALL_LOW_WATER)
        {
            joyinside_log_warn(TAG,
                               "stall detected (buf near-empty, ~no progress %lldms), abort & resume by Range",
                               (long long)(now - s_prog_ms));
            s_prog_pos = dctx->pos;
            s_prog_ms = now;
            return -1; /* 非停播中止，交由 book_task 执行 Range 续传 */
        }
    }
    /* 播放缓冲达到高水位时暂停当前 HTTP 请求。 */
    if (drv_us673_pending_bytes() >= DRV_US673_PLAY_RING_HIGH_WATER_BYTES)
    {
        _b.dl_paused = true;
        return -1;
    }
    return 0;
}

/**
 * @brief 从指定偏移下载章节数据并送入接收回调。
 * @param url 章节音频地址。
 * @param range_start 下载起始字节偏移。
 * @param dctx 下载上下文。
 * @return 当前分段完整下载返回 0，连接、读取或回调中止返回负数。
 */
static int book_http_download(const char *url, long range_start, book_dl_ctx_t *dctx)
{
    /* 建立 HTTPS 分段请求并校验响应元数据。 */
    book_http_response_t response =
    {
        0
    }; /* 本次响应头解析结果。 */
    esp_http_client_config_t cfg =
    {
        .url = url,
        .timeout_ms = 15000,
        .buffer_size = BOOK_DL_READ_BUF,
        .crt_bundle_attach = esp_crt_bundle_attach, /* 使用 IDF 证书包校验 HTTPS */
        .keep_alive_enable = false,                 /* 每个分段独立连接 */
        .event_handler = book_http_event,
        .user_data = &response,
    };
    /* 本次 HTTP 请求句柄。 */
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    /* HTTP 客户端创建失败时终止本段下载。 */
    if (!client)
    {
        return -1;
    }

    char *buf = (char *)app_mem_alloc_psram(BOOK_DL_READ_BUF); /* 外部内存读取缓冲 */
    int ret = -1;
    /* 读取缓冲分配失败时进入统一清理。 */
    if (!buf)
    {
        joyinside_log_err(TAG, "OOM read buffer");
        goto cleanup;
    }

    /* 断点偏移大于零时添加 Range 请求头。 */
    if (range_start > 0)
    {
        char range[40];
        snprintf(range, sizeof(range), "bytes=%ld-", range_start);
        esp_http_client_set_header(client, "Range", range);
    }

    /* HTTP 连接打开失败时进入统一清理。 */
    if (esp_http_client_open(client, 0) != ESP_OK)
    {
        joyinside_log_warn(TAG, "open failed (from=%ld)", range_start);
        goto cleanup;
    }

    /* 响应体声明长度。 */
    int64_t clen = esp_http_client_fetch_headers(client);
    /* HTTP 响应状态码。 */
    int status = esp_http_client_get_status_code(client);
    /* 状态码低于 200 或达到 300 时视为请求失败。 */
    if (status < 200 || status >= 300)
    {
        joyinside_log_warn(TAG, "http status=%d (from=%ld)", status, range_start);
        goto cleanup;
    }
    /* 续传必须返回 206，避免从头响应导致位置错乱。 */
    if (range_start > 0 && status != 206)
    {
        joyinside_log_warn(TAG, "resume expected 206 but got %d, abort", status);
        goto cleanup;
    }
    if (clen <= 0) /* 缺少 Content-Length 时失败。 */
    {
        joyinside_log_warn(TAG, "no Content-Length (clen=%lld), abort", (long long)clen);
        goto cleanup;
    }
    /* 含断点信息的章节总长度。 */
    int64_t response_total = clen;
    /* 服务端返回 206 时校验分段范围。 */
    if (status == 206)
    {
        const char *content_range = response.content_range;
        char range_unit[16] =
        {
            0
        }; /* Content-Range 单位字段。 */
        long long cr_start = -1, cr_end = -1, cr_total = -1;
        /* Content-Range 缺失、格式或单位错误、起止位置不符、长度不符，或总长度与上下文冲突时终止。 */
        if (content_range[0] == '\0' ||
            sscanf(content_range, "%15s %lld-%lld/%lld", range_unit, &cr_start, &cr_end, &cr_total) != 4 ||
            strcasecmp(range_unit, "bytes") != 0 || cr_start != range_start || cr_end < cr_start ||
            cr_end - cr_start + 1 != clen || cr_total <= cr_end ||
            (dctx && dctx->content_len > 0 && cr_total != dctx->content_len))
        {
            joyinside_log_warn(TAG,
                               "invalid Content-Range '%s' (from=%ld len=%lld), abort",
                               content_range ? content_range : "",
                               range_start,
                               (long long)clen);
            goto cleanup;
        }
        response_total = cr_total;
    }
    /* 下载上下文存在且总长度未知时记录响应总长度。 */
    if (dctx && dctx->content_len < 0)
    {
        /* 待写入上下文的章节总长度。 */
        int64_t total = response_total;
        /* 响应总长度超过 32 位范围时拒绝下载。 */
        if (total > INT32_MAX)
        {
            joyinside_log_warn(TAG, "content too large (%lld), abort", (long long)total);
            goto cleanup;
        }
        dctx->content_len = (int)total;
        xSemaphoreTake(_b.lock, portMAX_DELAY);
        _b.content_len = dctx->content_len;
        xSemaphoreGive(_b.lock);
        /* 按章节元数据计算的预缓冲目标。 */
        int target = book_prebuffer_bytes(dctx->content_len, dctx->duration_s);
        drv_us673_set_book_prebuffer_bytes(target);
        joyinside_log_info(TAG,
                           "prebuffer target: %dKB (~%ds audio, total=%dKB/%ds)",
                           target / 1024,
                           BOOK_PREBUFFER_SECONDS,
                           dctx->content_len / 1024,
                           dctx->duration_s);
    }

    /* 循环读取响应体并交给回调送入播放器。 */
    long cur = (range_start > 0) ? range_start : 0;
    while (1)
    {
        /* 收到停播请求或芯片重启请求时退出读取循环。 */
        if (_b.stop_req || _b.restart_req)
        {
            goto cleanup;
        }
        /* 本次读取的响应体字节数。 */
        int r = esp_http_client_read(client, buf, BOOK_DL_READ_BUF);
        /* 响应体读取失败时进入统一清理。 */
        if (r < 0)
        {
            goto cleanup; /* 读取错误或超时 */
        }
        if (r == 0) /* 连接结束时区分完整 EOF 与中途断开。 */
        {
            ret = esp_http_client_is_complete_data_received(client) ? 0 : -1;
            goto cleanup;
        }
        /* 接收回调因停止、背压或卡顿返回非零时结束当前请求。 */
        if (book_http_recv_cb(dctx, (unsigned char *)buf, r, (int)cur, (int)clen) != 0)
        {
            goto cleanup; /* 回调因唤醒、停播、缓冲或卡顿要求中止 */
        }
        cur += r;
    }

cleanup:
    /* 统一释放 HTTP 与读取资源。 */
    if (buf)
    {
        app_mem_free(buf);
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ret;
}

/**
 * @brief 等待本轮首个 TTS 音频帧。
 * @param base_seq 等待开始时的 TTS 帧序号。
 * @param timeout_ms 最大等待毫秒数。
 * @return 收到新 TTS 音频且未停播时返回 true，否则返回 false。
 */
static bool book_wait_tts_audio(uint32_t base_seq, int timeout_ms)
{
    /* 等待本轮首个 TTS 音频或超时中止。 */
    int64_t deadline = book_now_ms() + timeout_ms;
    while (!_b.stop_req && !_b.restart_req && _b.tts_audio_seq == base_seq)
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
    return !_b.stop_req && _b.tts_audio_seq != base_seq;
}

/**
 * @brief 等待播放器空闲、超时或中止。
 * @param timeout_ms 最大等待毫秒数。
 * @param dctx 下载上下文，可为 NULL。
 * @return 因停播请求结束返回 true，否则返回 false。
 */
static bool book_wait_inactive(int timeout_ms, book_dl_ctx_t *dctx)
{
    /* 清理旧通知并等待播放器空闲。 */
    (void)ulTaskNotifyTake(pdTRUE, 0); /* 丢弃前序轮次遗留的完成通知 */
    int64_t deadline = book_now_ms() + timeout_ms;
    while (!_b.stop_req)
    {
        /* 驱动报告重启待处理时锁存恢复请求。 */
        if (drv_us673_book_restart_pending())
        {
            _b.restart_req = true;
        }
        /* 已锁存重启请求时结束当前空闲等待。 */
        if (_b.restart_req)
        {
            break;
        }
        /* 提供下载上下文时更新排空进度。 */
        if (dctx)
        {
            /* 播放器当前待播字节数。 */
            long pending = drv_us673_pending_bytes();
            /* 最新播放百分比。 */
            int play_pct;
            /* 最新已播放字节数。 */
            long played;
            /* 播放百分比变化时输出排空日志。 */
            if (book_play_progress_changed(dctx, pending, &play_pct, &played))
            {
                joyinside_log_info(
                    TAG, "draining play %d%% (%ldKB) | buf %ldKB", play_pct, played / 1024, pending / 1024);
            }
        }
        /* 播放器已空闲时正常结束等待。 */
        if (!drv_us673_is_playing())
        {
            return false;
        }
        /* 距播放器等待截止时间的毫秒数。 */
        int64_t left = deadline - book_now_ms();
        /* 排空等待超时时退出循环。 */
        if (left <= 0)
        {
            break;
        }
        /* 本轮分段等待毫秒数。 */
        uint32_t wait_ms = (left > BOOK_WAIT_RECHECK_MS) ? BOOK_WAIT_RECHECK_MS : (uint32_t)left;
        /* 本轮任务通知等待节拍数。 */
        TickType_t ticks = pdMS_TO_TICKS(wait_ms);
        (void)ulTaskNotifyTake(pdTRUE, ticks > 0 ? ticks : 1);
    }
    return _b.stop_req;
}

/**
 * @brief 消费播放请求并驱动章节播放生命周期。
 * @param arg FreeRTOS 任务参数，未使用。
 * @return 无返回值。
 */
static void book_task(void *arg)
{
    /* 循环消费播放请求并驱动完整章节生命周期。 */
    (void)arg;
    for (;;)
    {
        xSemaphoreTake(_b.start_sem, portMAX_DELAY);

        /* 周期开始：在锁内原子接收请求并复制参数，避免并发释放。 */
        char *url = NULL, *id = NULL, *cid = NULL;
        /* inc_tts 表示是否等待前导 TTS，go 表示是否接收到待播请求。 */
        bool inc_tts = true, go;
        /* 本轮章节总时长。 */
        int duration_s = 0;
        /* 本轮恢复的章节总字节数。 */
        int start_content_len = 0;
        /* 本轮播放命令对应的 TTS 基准序号。 */
        uint32_t tts_base_seq = 0;
        /* 本轮下载起始偏移。 */
        long start_off = 0;
        xSemaphoreTake(_b.lock, portMAX_DELAY);
        go = _b.pending;
        /* 存在待播请求时接收并复制本轮参数。 */
        if (go)
        {
            _b.pending = false;
            _b.stop_req = false;
            _b.stop_by_wake = false;
            _b.restart_req = false;
            _b.state = BOOK_WAIT_TTS;
            start_off = _b.start_off;
            start_content_len = _b.start_content_len;
            _b.start_off = 0;
            _b.start_content_len = 0;
            _b.dl_pos = start_off;
            _b.content_len = start_content_len;
            _b.dl_paused = false;
            url = book_strdup(_b.url);
            id = book_strdup(_b.id);
            cid = book_strdup(_b.chapter_id);
            inc_tts = _b.include_tts;
            duration_s = _b.duration_s;
            tts_base_seq = _b.pending_tts_base_seq;
        }
        xSemaphoreGive(_b.lock);

        /* 待播请求已取消时跳过本轮。 */
        if (!go)
        {
            continue; /* 待播请求已被停播或唤醒取消 */
        }

        joyinside_log_info(TAG, "cycle start: id=%s cid=%s off=%ld inc_tts=%d", id, cid, start_off, inc_tts);

        /* 书流接管:取消 book_send_stop 武装的收尾开麦,防切章/重启时
           对话 TTS 播完 0x020D 误开麦 → US673 录音态播放卡死。 */
        drv_us673_clear_book_followup();

        /* URL、书籍标识或章节标识复制失败时释放副本并跳过。 */
        if (!url || !id || !cid)
        {
            app_mem_free(url);
            app_mem_free(id);
            app_mem_free(cid);
            joyinside_log_err(TAG, "cycle start OOM/params, skip");
            xSemaphoreTake(_b.lock, portMAX_DELAY);
            _b.state = BOOK_IDLE;
            xSemaphoreGive(_b.lock);
            continue;
        }

        /* 每轮都重启保活，避免沿用前一轮的停止状态。 */
        book_ping_rearm();

        /* 等待本轮前导 TTS 播完；未收到 TTS 时仍继续正文。 */
        if (inc_tts)
        {
            /* 是否在时限内收到前导 TTS。 */
            bool tts_seen = book_wait_tts_audio(tts_base_seq, BOOK_TTS_WAIT_START_MS);
            /* 未收到前导 TTS、未停播且播放器空闲时直接播放正文。 */
            if (!tts_seen && !_b.stop_req && !drv_us673_is_playing())
            {
                joyinside_log_warn(TAG, "includeTTS set but no lead-in TTS audio arrived, start body");
            }
        }
        book_wait_inactive(BOOK_TTS_WAIT_END_MS, NULL); /* 等待 TTS 播放结束 */

        /* 建立阶段：锁内复核中止状态并提交 STREAMING。 */
        bool aborted_early;
        xSemaphoreTake(_b.lock, portMAX_DELAY);
        aborted_early = _b.stop_req || drv_us673_wake_pending();
        /* 未停播且无唤醒请求时进入正文流状态。 */
        if (!aborted_early)
        {
            _b.state = BOOK_STREAMING;
            _b.start_ms = book_now_ms();
            drv_us673_uplink_block_begin();
            drv_us673_mic_stop();
            drv_us673_set_book(true);
        }
        xSemaphoreGive(_b.lock);

        if (aborted_early) /* 正文前中止时不操作已归新会话所有的通道。 */
        {
            _b.start_ms = book_now_ms();
            /* 正文前中止且不是唤醒导致时上报未完成。 */
            if (!_b.stop_by_wake)
            {
                book_send_stop(id, cid, duration_s, (int)_b.content_len, book_played_bytes_snapshot(), false);
            }
            goto cycle_end;
        }

        /* 上报开播并通过 HTTP 向 US673 流式送入正文。 */
        ai_outbound_book_play(id, cid);
        joyinside_log_info(TAG, "streaming: %s", url);

        /* 本轮下载位置、长度和进度上下文。 */
        book_dl_ctx_t dctx =
        {
            .pos = start_off,
            .content_len = start_content_len > 0 ? start_content_len : -1,
            .duration_s = duration_s,
            .last_play_pct = -1,
        };
        /* 已知章节总长度时按时长设置预缓冲。 */
        if (dctx.content_len > 0)
        {
            drv_us673_set_book_prebuffer_bytes(book_prebuffer_bytes(dctx.content_len, duration_s));
        }
        /* ret 为下载结果，stall 为连续无进展次数，attempts 为请求次数，drops 为断流次数，recovers 为恢复次数。 */
        int ret = 0, stall = 0, attempts = 0, drops = 0, recovers = 0;
        /* 本轮下载起始时间。 */
        int64_t dl_start = book_now_ms();
    stream_again:
        while (!_b.stop_req)
        {
            /* 检测到芯片重启并恢复成功时清除连续卡顿计数。 */
            if (book_recover_restart(&dctx, &recovers))
            {
                stall = 0;
            }
            /* 恢复检查后已请求停播时退出下载循环。 */
            if (_b.stop_req)
            {
                break;
            }
            /* 本次分段请求前的下载位置。 */
            long before = dctx.pos;
            attempts++;
            /* 本次分段请求起始时间。 */
            int64_t seg_t0 = book_now_ms();
            joyinside_log_info(TAG, "GET#%d start from=%ld/%d", attempts, before, dctx.content_len);
            ret = book_http_download(url, (dctx.pos == 0) ? 0 : dctx.pos, &dctx);
            /* 本次分段请求耗时。 */
            int64_t seg_ms = book_now_ms() - seg_t0;
            /* 本次分段新增下载字节数。 */
            long seg_bytes = dctx.pos - before;
            /* 本次分段平均下载速率。 */
            int seg_kbps = (seg_ms > 0) ? (int)((long long)seg_bytes * 1000 / 1024 / (long long)seg_ms) : 0;
            joyinside_log_info(TAG,
                               "GET#%d end ret=%d +%ldB in %lldms (%dKB/s) pos=%ld/%d",
                               attempts,
                               ret,
                               seg_bytes,
                               (long long)seg_ms,
                               seg_kbps,
                               dctx.pos,
                               dctx.content_len);
            /* 分段结束后检测到重启并恢复成功时重新请求。 */
            if (book_recover_restart(&dctx, &recovers))
            {
                stall = 0;
                continue;
            }
            /* 分段结束后已请求停播时退出下载循环。 */
            if (_b.stop_req)
            {
                break;
            }
            /* 当前分段完整结束时检查是否仍需续传。 */
            if (ret == 0)
            {
                /* 已知总长度且当前位置未到结尾时继续 Range 续传。 */
                if (dctx.content_len > 0 && dctx.pos < dctx.content_len)
                {
                    joyinside_log_info(
                        TAG, "partial segment complete at %ld/%d, continue Range", dctx.pos, dctx.content_len);
                    stall = 0;
                    continue;
                }
                break;
            }
            /* 当前位置达到已知总长度时按下载完成处理。 */
            if (dctx.content_len > 0 && dctx.pos >= dctx.content_len)
            {
                ret = 0;
                break;
            }
            /* 达到高水位时暂停下载，等待缓冲降至低水位。 */
            if (_b.dl_paused)
            {
                _b.dl_paused = false;
                joyinside_log_info(TAG, "buffer full, pause DL; idle until low-water %dKB", BOOK_RING_LOW_WATER / 1024);
                /* 空闲无消耗时先告警，超时后限次重启并从头播放。 */
                long idle_ref = drv_us673_pending_bytes();
                int64_t idle_ms = book_now_ms(); /* 最近一次实际消耗时间 */
                int64_t last_warn = 0;           /* 15 秒告警节流 */
                while (!_b.stop_req && drv_us673_pending_bytes() > BOOK_RING_LOW_WATER)
                {
                    /* 当前待播缓冲字节数。 */
                    long p = drv_us673_pending_bytes();
                    /* 当前高水位等待时间。 */
                    int64_t now = book_now_ms();
                    /* 高水位等待期间恢复芯片成功时重置空闲基线。 */
                    if (book_recover_restart(&dctx, &recovers))
                    {
                        idle_ms = now;
                        last_warn = now;
                        break;
                    }
                    /* 待播缓冲减少时刷新最近消耗位置和时间。 */
                    if (p < idle_ref)
                    {
                        idle_ref = p;
                        idle_ms = now;
                    }
                    /* 告警间隔和无消耗时长均达到阈值时记录卡顿。 */
                    if (now - last_warn >= BOOK_IDLE_NODRAIN_MS && now - idle_ms >= BOOK_IDLE_NODRAIN_MS)
                    {
                        joyinside_log_warn(
                            TAG,
                            "idle no-drain %lldms (buf ~%ldKB held: US673 stalled or prompt busy), keep waiting",
                            (long long)(now - idle_ms),
                            (long)(p / 1024));
                        last_warn = now;
                    }
                    /* 卡顿常发生在 ID3v2 标签内，故从头重播而非精确续传。 */
                    if (recovers < BOOK_RECOVER_MAX && now - idle_ms >= BOOK_IDLE_RECOVER_MS)
                    {
                        recovers++;
                        joyinside_log_warn(TAG,
                                           "idle no-drain %lldms, self-heal #%d: restart US673 & replay from head",
                                           (long long)(now - idle_ms),
                                           recovers);
                        /* 播放器恢复成功时从头重播并重置进度。 */
                        if (drv_us673_book_recover())
                        {
                            dctx.pos = 0; /* 从头重播 */
                            dctx.last_play_pct = -1;
                            _b.dl_pos = 0;
                            idle_ms = now; /* 重置重播后的无消耗计时 */
                            last_warn = now;
                            break; /* 退出空闲循环并从零重新请求 */
                        }
                        joyinside_log_err(TAG,
                                          "book recover failed (%d/%d): US673 unresponsive, abort round",
                                          recovers,
                                          BOOK_RECOVER_MAX);
                        _b.stop_req = true;
                        break;
                    }
                    /* 暂停下载期间的播放百分比。 */
                    int play_pct;
                    /* 暂停下载期间的已播放字节数。 */
                    long played;
                    /* 暂停下载期间播放百分比变化时记录排空进度。 */
                    if (book_play_progress_changed(&dctx, p, &play_pct, &played))
                    {
                        joyinside_log_info(TAG,
                                           "idle(DL paused) play %d%% (%ldKB) | buf %ldKB -> drain to low %dKB",
                                           play_pct,
                                           played / 1024,
                                           p / 1024,
                                           BOOK_RING_LOW_WATER / 1024);
                    }
                    vTaskDelay(pdMS_TO_TICKS(BOOK_POLL_MS));
                }
                continue; /* 降至低水位后重新 Range 请求，中止则由外层收尾 */
            }
            /* 分段下载位置前进时清除连续无进展计数。 */
            if (dctx.pos > before)
            {
                stall = 0;
            }
            /* 分段下载位置未前进时累计连续卡顿次数。 */
            else
            {
                stall++;
            }
            drops++;
            /* 连续无进展次数达到上限时放弃续传。 */
            if (stall >= BOOK_DL_MAX_STALL)
            {
                joyinside_log_warn(
                    TAG, "resume stalled at %ld/%d, give up (drops=%d)", dctx.pos, dctx.content_len, drops);
                break;
            }
            joyinside_log_warn(
                TAG, "stream dropped at %ld/%d, resume by Range (drop#%d)", dctx.pos, dctx.content_len, drops);
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(BOOK_DL_RESUME_DELAY_MS));
        }
        /* 本轮累计下载耗时。 */
        int64_t dl_ms = book_now_ms() - dl_start;
        /* 本轮平均下载速率。 */
        int avg_kbps = (dl_ms > 0) ? (int)((long long)dctx.pos * 1000 / 1024 / (long long)dl_ms) : 0;
        joyinside_log_info(TAG,
                           "chapter summary: %ld/%dB attempts=%d drops=%d in %lldms avg=%dKB/s ret=%d aborted=%d",
                           dctx.pos,
                           dctx.content_len,
                           attempts,
                           drops,
                           (long long)dl_ms,
                           avg_kbps,
                           ret,
                           _b.stop_req);

        /* 停播上报使用的章节总字节数。 */
        int stop_content_len = dctx.content_len > 0 ? dctx.content_len : (int)_b.content_len;
        /* 收到停播请求时按唤醒来源执行中止收尾。 */
        if (_b.stop_req)
        {
            joyinside_log_info(TAG, "aborted (by_wake=%d)", _b.stop_by_wake);
            /* 云端停播时清通道并上报；唤醒时等待云端根据用户意图下发播控。 */
            if (!_b.stop_by_wake)
            {
                /* 停播时的已播放字节位置。 */
                long played = book_played_bytes_snapshot();
                book_force_end_owned();
                book_send_stop(id, cid, duration_s, stop_content_len, played, false);
            }
        }
        /* 未停播但下载失败时强制结束播放器并上报未完成。 */
        else if (ret != 0)
        {
            /* 续传全部失败后强制停播，避免欠载残留噪声。 */
            joyinside_log_warn(TAG, "http download ret=%d, hard-stop US673 (not-finished)", ret);
            /* 下载失败时的已播放字节位置。 */
            long played = book_played_bytes_snapshot();
            book_force_end_owned();
            book_send_stop(id, cid, duration_s, stop_content_len, played, false);
        }
        /* 下载成功但正文为零字节时上报未完成。 */
        else if (dctx.pos == 0)
        {
            /* 零字节完成不得上报结束，避免服务端跳至下一章。 */
            joyinside_log_warn(TAG, "zero-byte download (empty/invalid URL), report not-finished");
            book_send_stop(id, cid, duration_s, stop_content_len, book_played_bytes_snapshot(), false);
        }
        /* 下载正常完成且非空时标记发送完成并等待排空。 */
        else
        {
            /* 正常 EOF 后标记数据已送完，并等待 US673 排空。 */
            joyinside_log_info(TAG, "download EOF, draining US673");
            drv_us673_book_all_sent();
            book_wait_inactive(BOOK_DRAIN_WAIT_MS, &dctx);
            /* 排空期间芯片重启且恢复成功时从头重新下载。 */
            if (book_recover_restart(&dctx, &recovers))
            {
                ret = 0;
                goto stream_again;
            }
            /* 排空后的已播放字节位置。 */
            long played = book_played_bytes_snapshot();
            /* 排空期间由唤醒中止时保留云端播控决定权。 */
            if (_b.stop_by_wake)
            {
                /* 排空期被唤醒时不主动上报，等待云端播控决定停播或续播。 */
            }
            /* 排空结束且非唤醒中止时完成播放器收尾。 */
            else
            {
                /* 播放器排空是否触发看门狗超时。 */
                bool drain_timed_out = drv_us673_book_drain_timed_out();
                /* 播放器是否已正常排空。 */
                bool drained = !drv_us673_is_playing() && !drain_timed_out;
                /* 未正常排空或收到停播请求时强制释放播放器。 */
                if (!drained || _b.stop_req)
                {
                    joyinside_log_warn(TAG,
                                       "book drain did not finish%s, force-ending player",
                                       drain_timed_out ? " (watchdog timeout)" : "");
                    book_force_end_owned();
                }
                book_send_stop(id, cid, duration_s, stop_content_len, played, drained && !_b.stop_req);
            }
        }

    cycle_end:
        drv_us673_set_book(false); /* 退出有声书模式，不再将普通 TTS 间隙视为欠载 */
        xSemaphoreTake(_b.lock, portMAX_DELAY);
        _b.state = BOOK_IDLE; /* 锁内归稳，保活回调随后停止 */
        xSemaphoreGive(_b.lock);
        joyinside_log_info(TAG, "cycle end: back to IDLE (id=%s cid=%s)", id, cid);
        app_mem_free(url);
        app_mem_free(id);
        app_mem_free(cid);
    }
}

/**
 * @brief 重启一次性保活定时器。
 * @return 无返回值。
 */
static void book_ping_rearm(void)
{
    esp_timer_stop(_b.ping_timer); /* 未运行时的错误可忽略 */
    esp_timer_start_once(_b.ping_timer, (uint64_t)BOOK_PING_INTERVAL_MS * 1000);
}

/**
 * @brief 向保活任务投递定时信号。
 * @param arg 定时器回调参数，未使用。
 * @return 无返回值。
 */
static void book_ping_timer_cb(void *arg)
{
    /* 定时器仅投递保活信号量。 */
    (void)arg;
    /* 保活信号量已创建时投递定时事件。 */
    if (_b.ping_sem)
    {
        xSemaphoreGive(_b.ping_sem);
    }
}

/**
 * @brief 串行发送有声书保活并处理链路失效。
 * @param arg FreeRTOS 任务参数，未使用。
 * @return 无返回值。
 */
static void book_ping_task(void *arg)
{
    /* 串行发送保活并根据链路状态决定重试或停播。 */
    (void)arg;
    for (;;)
    {
        /* 保活信号量获取失败时继续等待下一次触发。 */
        if (xSemaphoreTake(_b.ping_sem, portMAX_DELAY) != pdTRUE)
        {
            continue;
        }
        /* 仅在确已结束且无待播请求时停止保活。 */
        if ((_b.state == BOOK_IDLE || _b.stop_req) && !_b.pending)
        {
            joyinside_log_info(TAG,
                               "ping: skip (state=%d stop_req=%d pending=%d) — keepalive stopped",
                               _b.state,
                               _b.stop_req,
                               _b.pending);
            continue;
        }
        /* 本次保活发送结果。 */
        esp_err_t pr = ai_outbound_book_ping();
        /* 保活发送成功时清零失败计数并重新武装定时器。 */
        if (pr == ESP_OK)
        {
            _b.ping_fail = 0;
            ai_chat_timer_tick(); /* 仅发送成功才刷新会话计时 */
            book_ping_rearm();    /* 安排下一次一秒保活 */
            continue;
        }
        /* 未处于重连、WebSocket 已失活且连续失败达到上限时停止播放。 */
        else if (!ai_reconnect_is_pending() && !ai_ws_client_is_active() && ++_b.ping_fail >= BOOK_PING_FAIL_MAX)
        {
            /* WebSocket 会话失效时停播；重连期间仍保留恢复机会。 */
            joyinside_log_warn(TAG, "ping failed x%d, WS session dead -> stop book", _b.ping_fail);
            _b.stop_req = true;
            book_wake_waiter();
            continue; /* 不再重启保活 */
        }
        joyinside_log_warn(TAG,
                           "ping failed (pr=%d, fail=%d, reconnecting=%d active=%d) — re-arm and retry",
                           pr,
                           _b.ping_fail,
                           ai_reconnect_is_pending(),
                           ai_ws_client_is_active());
        book_ping_rearm(); /* 成功、瞬态失败或重连中均继续保活 */
    }
}

/**
 * @brief 延迟创建有声书同步对象、定时器和任务。
 * @return 成功返回 0，初始化失败返回 -1。
 */
static int book_lazy_init(void)
{
    /* 已初始化时直接返回。 */
    if (_b.inited)
    {
        return 0;
    }
    /* 创建同步对象、定时器及工作任务。 */
    _b.lock = xSemaphoreCreateMutex();
    _b.start_sem = xSemaphoreCreateBinary();
    _b.ping_sem = xSemaphoreCreateBinary();
    esp_timer_create_args_t ping_args =
    {
        .callback = book_ping_timer_cb,
        .name = "book_ping"
    }; /* 保活定时器创建参数。 */
    if (!_b.lock || !_b.start_sem || !_b.ping_sem || esp_timer_create(&ping_args, &_b.ping_timer) != ESP_OK)
    {
        joyinside_log_err(TAG, "lazy init failed");
        return -1;
    }
    /* 有声书任务优先级低于 WS_CLIENT，避免阻塞 TLS 解密与心跳。 */
    const app_task_spec_t book_spec =
    {
        .name = "book",
        .fn = book_task,
        .stack_bytes = APP_TASK_STACK_BOOK,
        .priority = APP_TASK_PRIO_BOOK,
        .core_id = APP_TASK_CORE_ANY,
        .caps = MALLOC_CAP_SPIRAM,
    };
    /* 播放任务创建失败或未返回任务句柄时初始化失败。 */
    if (app_task_create(&book_spec, NULL, &_b.task) != ESP_OK || !_b.task)
    {
        joyinside_log_err(TAG, "create task failed");
        return -1;
    }
    /* 保活任务优先于下载任务，避免发送饥饿。 */
    const app_task_spec_t ping_spec =
    {
        .name = "book_ping",
        .fn = book_ping_task,
        .stack_bytes = APP_TASK_STACK_BOOK_PING,
        .priority = APP_TASK_PRIO_BOOK_PING,
        .core_id = APP_TASK_CORE_ANY,
        .caps = MALLOC_CAP_SPIRAM,
    };
    /* 保活任务创建失败时初始化失败。 */
    if (app_task_create(&ping_spec, NULL, NULL) != ESP_OK)
    {
        joyinside_log_err(TAG, "create ping task failed");
        return -1;
    }
    _b.inited = true;
    joyinside_log_info(TAG, "lazy init OK: book+ping tasks + ping timer ready");
    return 0;
}

/* 对外接口 */

/**
 * @brief 保存待播放章节参数。
 * @param id 书籍标识。
 * @param chapter_id 章节标识。
 * @param audio_url 章节音频地址。
 * @param include_tts 是否包含前导 TTS。
 * @param duration_s 章节总时长，单位秒。
 * @return 成功返回 ESP_OK，参数或初始化失败返回对应错误码。
 */
esp_err_t
ai_book_set_params(const char *id, const char *chapter_id, const char *audio_url, bool include_tts, int duration_s)
{
    /* 校验并原子更新待播放章节参数。 */
    if (!id || !chapter_id || !audio_url)
    {
        joyinside_log_err(TAG, "set_params: id/chapter_id/audio_url required");
        return ESP_ERR_INVALID_ARG;
    }
    /* 延迟初始化失败时拒绝缓存章节参数。 */
    if (book_lazy_init() != 0)
    {
        return ESP_FAIL;
    }

    xSemaphoreTake(_b.lock, portMAX_DELAY);
    app_mem_free(_b.id);
    app_mem_free(_b.chapter_id);
    app_mem_free(_b.url);
    _b.id = book_strdup(id);
    _b.chapter_id = book_strdup(chapter_id);
    _b.url = book_strdup(audio_url);
    _b.include_tts = include_tts;
    _b.duration_s = duration_s > 0 ? duration_s : 0;
    xSemaphoreGive(_b.lock);
    return ESP_OK;
}

/**
 * @brief 在持锁状态下清除断点续播上下文。
 * @return 无返回值。
 */
static void book_resume_ctx_clear_locked(void)
{
    /* 在持锁状态下清空断点续播上下文。 */
    _b.start_off = 0;
    _b.start_content_len = 0;
    /* 不存在续播标记且各续播字符串均为空时无需释放。 */
    if (!_b.resume_pending && !_b.resume_url && !_b.resume_id && !_b.resume_cid)
    {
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

/**
 * @brief 原子切换参数并启动指定章节。
 * @param id 书籍标识。
 * @param chapter_id 章节标识。
 * @param audio_url 章节音频地址。
 * @param include_tts 是否包含前导 TTS。
 * @param duration_s 章节总时长，单位秒。
 * @return 成功返回 ESP_OK，状态、参数、内存或初始化异常返回对应错误码。
 */
esp_err_t ai_book_start(const char *id, const char *chapter_id, const char *audio_url, bool include_tts, int duration_s)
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
    /* 预先复制新章节参数，确保切换过程可回滚。 */
    char *new_id = book_strdup(id);
    char *new_cid = book_strdup(chapter_id);
    char *new_url = book_strdup(audio_url);
    /* 任一新章节字符串复制失败时释放全部临时副本。 */
    if (!new_id || !new_cid || !new_url)
    {
        app_mem_free(new_id);
        app_mem_free(new_cid);
        app_mem_free(new_url);
        return ESP_ERR_NO_MEM;
    }

    /* 锁内结束旧章节并提交新请求。 */
    bool wake = false;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    /* 旧章节仍活动时请求其停止并唤醒播放任务。 */
    if (_b.state != BOOK_IDLE)
    {
        _b.stop_req = true;
        wake = true;
        /* 旧章节仍持有播放器时记录实际播放位置并结束所有权。 */
        if (drv_us673_book_owns_player())
        {
            /* 结束旧播放器前的实际播放位置。 */
            long played = _b.dl_pos - drv_us673_pending_bytes();
            /* 播放器所有权成功结束时保存非负播放位置。 */
            if (book_force_end_owned())
            {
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

    /* 唤醒任务并重启保活。 */
    if (wake)
    {
        book_wake_waiter();
    }
    _b.ping_fail = 0;
    book_ping_rearm();
    xSemaphoreGive(_b.start_sem);
    joyinside_log_info(TAG, "start: params applied atomically + play armed");
    return ESP_OK;
}

/**
 * @brief 使用已保存参数启动章节播放。
 * @return 成功返回 ESP_OK，状态或初始化失败返回对应错误码。
 */
esp_err_t ai_book_play(void)
{
    /* 校验状态并武装当前章节播放。 */
    if (drv_us673_is_ota_running())
    {
        return ESP_ERR_INVALID_STATE;
    }
    /* 延迟初始化失败时拒绝播放。 */
    if (book_lazy_init() != 0)
    {
        return ESP_FAIL;
    }
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    /* 待播请求尚未消费时以后到请求覆盖。 */
    if (_b.pending)
    {
        joyinside_log_warn(TAG, "new play supersedes a not-yet-started chapter");
    }
    book_resume_ctx_clear_locked(); /* 显式新章节使待续播上下文失效 */
    _b.start_off = 0;
    _b.start_content_len = 0;
    _b.pending = true;
    _b.pending_tts_base_seq = _b.tts_audio_seq;
    /* 上一章节仍活动时请求其收尾。 */
    if (_b.state != BOOK_IDLE)
    {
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

/**
 * @brief 在持锁状态下中止当前章节并取消待播请求。
 * @param clear_resume 是否同时清除断点续播上下文。
 * @return 无返回值。
 */
static void book_halt_locked(bool clear_resume)
{
    /* 取消待播请求，并按需清除续播上下文。 */
    _b.pending = false; /* 取消尚未开始的章节 */
    if (clear_resume)
    {
        book_resume_ctx_clear_locked(); /* 显式停播使续播上下文失效 */
    }
    /* 当前章节未空闲时锁存停播请求并唤醒任务。 */
    if (_b.state != BOOK_IDLE)
    {
        /* 保留唤醒锁存，仅在下一播放周期开始时清除。 */
        _b.stop_req = true;
        book_wake_waiter();
    }
}

/**
 * @brief 显式停止播放并清除续播上下文。
 * @return 成功返回 ESP_OK。
 */
esp_err_t ai_book_stop(void)
{
    /* 显式停播并清除续播上下文。 */
    if (!_b.inited)
    {
        return ESP_OK;
    }
    /* 停播后的状态快照。 */
    book_state_t st;
    /* pending_v 为待播快照，stop_req_v 为停播请求快照。 */
    bool pending_v, stop_req_v;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    book_halt_locked(true); /* 显式停播：中止并清除续播 */
    st = _b.state;
    pending_v = _b.pending;
    stop_req_v = _b.stop_req;
    xSemaphoreGive(_b.lock);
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
    if (!_b.inited)
    {
        return ESP_OK;
    }
    /* 中止后的状态快照。 */
    book_state_t st;
    /* pending_v 为待播快照，stop_req_v 为停播请求快照。 */
    bool pending_v, stop_req_v;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    book_halt_locked(false); /* 会话收尾：中止但保留续播上下文 */
    st = _b.state;
    pending_v = _b.pending;
    stop_req_v = _b.stop_req;
    xSemaphoreGive(_b.lock);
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
    if (!_b.inited)
    {
        return false;
    }
    /* 待续播状态查询结果。 */
    bool v;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    v = _b.resume_pending;
    xSemaphoreGive(_b.lock);
    return v;
}

/**
 * @brief 查询有声书是否持有正文播放器。
 * @return 已初始化且持有播放器返回 true，否则返回 false。
 */
bool ai_book_body_is_streaming(void)
{
    /* 查询正文播放器是否仍由有声书持有。 */
    return _b.inited && drv_us673_book_owns_player();
}

/**
 * @brief 记录 TTS 音频帧并唤醒等待任务。
 * @return 无返回值。
 */
void ai_book_on_tts_audio(void)
{
    /* 记录 TTS 帧并唤醒等待任务。 */
    if (_b.inited)
    {
        _b.tts_audio_seq++;
        /* 当前正在等待前导 TTS 时唤醒播放任务。 */
        if (_b.state == BOOK_WAIT_TTS)
        {
            book_wake_waiter();
        }
    }
}

/**
 * @brief 在回复播放结束时唤醒有声书状态机。
 * @return 无返回值。
 */
void ai_book_on_reply_finished(void)
{
    /* 回复播放结束时唤醒有声书状态机。 */
    if (_b.inited && _b.state != BOOK_IDLE)
    {
        book_wake_waiter();
    }
}

/**
 * @brief 记录 US673 重启并唤醒恢复流程。
 * @return 无返回值。
 */
void ai_book_on_us673_restart(void)
{
    /* 记录播放芯片重启并唤醒恢复流程。 */
    if (_b.inited && _b.state != BOOK_IDLE)
    {
        /* 驱动确认存在重启事件时锁存恢复请求。 */
        if (drv_us673_book_restart_pending())
        {
            _b.restart_req = true;
        }
        book_wake_waiter();
    }
}

/**
 * @brief 用户唤醒时中止书流并保存可续播断点。
 * @return 无返回值。
 */
void ai_book_on_wake(void)
{
    /* 用户唤醒时中止当前书流并保存可续播断点。 */
    if (!_b.inited)
    {
        return;
    }
    /* 是否需要唤醒播放任务。 */
    bool notify = false;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    /* 是否存在被新请求替换的待播章节。 */
    bool superseded = _b.pending;
    _b.pending = false; /* 取消待播章节，将通道交给新会话 */
    if (_b.state != BOOK_IDLE && !_b.stop_by_wake)
    {
        /* 在播放器环形缓冲清空前锁存首次唤醒。 */
        _b.stop_by_wake = true;
        _b.stop_req = true;
        /* 待播替换请求被唤醒取消时清除不可恢复上下文。 */
        if (superseded)
        {
            book_resume_ctx_clear_locked();
            _b.start_off = 0;
            _b.start_content_len = 0;
            notify = true;
            joyinside_log_info(TAG, "on_wake: pending replacement canceled; outgoing chapter not resumable");
        }
        /* 没有待播替换请求时保存当前章节断点。 */
        else
        {
            /* 唤醒前保存断点和章节上下文，供对话结束后续播。 */
            app_mem_free(_b.resume_url);
            app_mem_free(_b.resume_id);
            app_mem_free(_b.resume_cid);
            _b.resume_url = book_strdup(_b.url);
            _b.resume_id = book_strdup(_b.id);
            _b.resume_cid = book_strdup(_b.chapter_id);
            _b.resume_duration_s = _b.duration_s;
            _b.resume_content_len = (int)_b.content_len;
            /* 扣除待播缓冲后的实际播放位置。 */
            long pp = _b.dl_pos - drv_us673_pending_bytes();
            _b.resume_off = (pp > 0) ? pp : 0;
            _b.resume_pending = (_b.resume_url && _b.resume_id && _b.resume_cid);
            notify = true;
            joyinside_log_info(
                TAG, "on_wake: abort active book, resume armed off=%ld (state=%d)", _b.resume_off, _b.state);
        }
    }
    /* 当前已空闲时仅记录无需打断。 */
    else if (_b.state == BOOK_IDLE)
    {
        joyinside_log_info(TAG, "on_wake: no active book (state=IDLE)");
    }
    /* 已有唤醒中止锁存时忽略重复唤醒。 */
    else
    {
        joyinside_log_info(TAG, "on_wake: duplicate wake ignored (state=%d)", _b.state);
    }
    xSemaphoreGive(_b.lock);
    /* 本次唤醒改变了播放状态时通知任务处理。 */
    if (notify)
    {
        book_wake_waiter();
    }
}

/**
 * @brief 从已保存断点恢复章节播放。
 * @return 成功返回 ESP_OK，OTA 运行时返回 ESP_ERR_INVALID_STATE。
 */
esp_err_t ai_book_resume(void)
{
    /* 恢复保存的章节上下文并从断点重新启动书流。 */
    if (drv_us673_is_ota_running())
    {
        return ESP_ERR_INVALID_STATE;
    }
    /* 模块未初始化时无需恢复。 */
    if (!_b.inited)
    {
        return ESP_OK;
    }
    /* 恢复播放使用的断点偏移。 */
    long off = 0;
    /* 是否已成功装载并触发续播。 */
    int trig = 0;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    /* 续播标记及 URL、书籍和章节标识均有效时转移上下文。 */
    if (_b.resume_pending && _b.resume_url && _b.resume_id && _b.resume_cid)
    {
        app_mem_free(_b.url);
        app_mem_free(_b.id);
        app_mem_free(_b.chapter_id);
        _b.url = _b.resume_url; /* 转移所有权，无需重新复制 */
        _b.id = _b.resume_id;
        _b.chapter_id = _b.resume_cid;
        _b.resume_url = _b.resume_id = _b.resume_cid = NULL;
        _b.duration_s = _b.resume_duration_s;
        _b.resume_duration_s = 0;
        _b.start_off = _b.resume_off; /* 下一周期首次 GET 从断点续传 */
        _b.start_content_len = _b.resume_content_len;
        _b.resume_content_len = 0;
        _b.include_tts = false; /* 本地续播不包含云端前导 TTS */
        _b.pending = true;
        _b.pending_tts_base_seq = _b.tts_audio_seq;
        /* 恢复时旧播放仍未空闲则先请求其停止。 */
        if (_b.state != BOOK_IDLE)
        {
            _b.stop_req = true; /* 唤醒后通常已处于空闲，此处作为兜底 */
            book_wake_waiter();
        }
        _b.resume_pending = false;
        off = _b.start_off;
        trig = 1;
    }
    xSemaphoreGive(_b.lock);
    /* 成功装载续播上下文时重启保活并触发播放。 */
    if (trig)
    {
        _b.ping_fail = 0;
        book_ping_rearm();
        xSemaphoreGive(_b.start_sem);
        joyinside_log_info(TAG, "resume from off=%ld", off);
    }
    return ESP_OK;
}
