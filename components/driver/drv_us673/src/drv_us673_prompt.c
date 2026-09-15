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

/* 提示音模块日志标签。 */
static const char *TAG = "us673_prompt";

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "app_mem.h"
#include "esp_timer.h"
#include "joyinside_log.h"

#define PROMPT_MOUNT_BASE "/v/"
#define PROMPT_BUF_SIZE (32 * 1024)
#define PROMPT_PATH_MAX 96
#define PROMPT_DEFERRED_MAX 4
#define PROMPT_STOP_WAIT_MS 1200
#define PROMPT_START_GET_WAIT_MS 1200
#define PROMPT_DRAIN_WAIT_MS 10000
#define PROMPT_START_RETRY 3
#define PROMPT_SILENCE_FRAMES 3

typedef enum
{
    PST_IDLE = 0, /* 空闲，无当前提示音请求 */
    PST_STOPPING, /* 等待停止确认 */
    PST_STARTING, /* 等待首次GET */
    PST_FEEDING,  /* 正在响应GET */
    PST_DRAINING, /* 等待播放完成 */
} prompt_stage_t;

typedef struct
{
    uint32_t owner_gen;         /* 请求所属播放器代际 */
    bool took_book;             /* 是否加入书流接管批次 */
    uint32_t takeover_id;       /* 接管批次编号 */
    char path[PROMPT_PATH_MAX]; /* 提示音完整路径 */
} prompt_request_t;

/* 提示音模块唯一运行状态。 */
static struct
{
    uint8_t *buf;                                   /* 提示音数据 */
    int len;                                        /* 有效字节数 */
    int read;                                       /* 已发送字节数 */
    SemaphoreHandle_t idle_sem;                     /* 全部请求终态信号 */
    SemaphoreHandle_t arb_mutex;                    /* 保护仲裁计数 */
    uint32_t takeover_seq;                          /* 接管批次序号 */
    uint32_t takeover_active;                       /* 当前接管批次 */
    int takeover_pending;                           /* 批次内未结算数 */
    int pending;                                    /* 全部未结算数 */
    drv_us673_prompt_takeover_cb_t takeover_cb;     /* 预留接管回调 */
    drv_us673_prompt_done_cb_t done_cb;             /* 终态回调 */
    void *cb_ctx;                                   /* 回调上下文 */
    volatile prompt_stage_t stage;                  /* 当前阶段 */
    prompt_request_t request;                       /* 当前请求 */
    prompt_request_t deferred[PROMPT_DEFERRED_MAX]; /* 延后请求环 */
    int deferred_head;                              /* 延后环读位置 */
    int deferred_tail;                              /* 延后环写位置 */
    int deferred_count;                             /* 延后请求数 */
    int start_attempts;                             /* START尝试次数 */
    int64_t stage_since;                            /* 阶段开始时间 */
    bool resume_book;                               /* 结束后恢复书流 */
    bool follow_feed;                               /* 结束后继续云流 */
} s_prompt;

/**
 * @brief 切换提示音阶段并重置该阶段的超时起点。
 * @param stage 目标提示音阶段。
 * @return 无返回值。
 */
static void prompt_stage_set(prompt_stage_t stage)
{
    s_prompt.stage = stage;
    s_prompt.stage_since = esp_timer_get_time();
}

/**
 * @brief 根据 MPEG 版本、Layer III 码率、采样率和 padding 计算单帧长度；非法头返回 0。
 * @param h MP3 帧头指针。
 * @return 合法帧头对应的字节数；帧头非法时返回 0。
 */
static int prompt_mp3_frame_len(const uint8_t *h)
{
    /* 业务条件：h[0] 非= 0xFF 或 (h[1] & 0xE0) 非= 0xE0；其中各项任一成立即触发。 */
    if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0)
    {
        return 0;
    }
    /* MPEG 版本编码，用于当前处理。 */
    int ver = (h[1] >> 3) & 3;
    /* MPEG 层编码，用于当前处理。 */
    int layer = (h[1] >> 1) & 3;
    /* 码率表索引，用于当前处理。 */
    int bri = (h[2] >> 4) & 0xF;
    /* 采样率表索引，用于当前处理。 */
    int sri = (h[2] >> 2) & 3;
    /* 帧填充位，用于当前处理。 */
    int pad = (h[2] >> 1) & 1;
    /* 业务条件：ver == 1 或 layer 非= 1 或 bri == 0 或 bri == 15 或 sri == 3；其中各项任一成立即触发。 */
    if (ver == 1 || layer != 1 || bri == 0 || bri == 15 || sri == 3)
    {
        return 0;
    }
    /* MPEG-1 码率表，用于当前处理。 */
    static const int br1[16] =
    {
        0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0
    };
    /* MPEG-2/2.5 码率表，用于当前处理。 */
    static const int br2[16] =
    {
        0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0
    };
    /* MPEG-1 采样率表，用于当前处理。 */
    static const int sr1[4] =
    {
        44100, 48000, 32000, 0
    };
    /* MPEG-2 采样率表，用于当前处理。 */
    static const int sr2[4] =
    {
        22050, 24000, 16000, 0
    };
    /* MPEG-2.5 采样率表，用于当前处理。 */
    static const int sr25[4] =
    {
        11025, 12000, 8000, 0
    };
    /* 当前帧码率，用于当前处理。 */
    int br = (ver == 3 ? br1[bri] : br2[bri]) * 1000;
    /* 当前帧采样率，用于当前处理。 */
    int sr = ver == 3 ? sr1[sri] : (ver == 2 ? sr2[sri] : sr25[sri]);
    /* 业务条件：br == 0 或 sr == 0；其中各项任一成立即触发。 */
    if (br == 0 || sr == 0)
    {
        return 0;
    }
    return (ver == 3 ? 144 : 72) * br / sr + pad;
}

/**
 * @brief 校验提示音名称并拼成语音分区绝对路径，禁止路径分隔符越界访问。
 * @param name 提示音文件名。
 * @param out 输出路径缓冲区。
 * @param out_size 输出缓冲区容量。
 * @return 文件名合法且路径完整写入时返回 true，否则返回 false。
 */
static bool prompt_name_to_path(const char *name, char *out, int out_size)
{
    /* 业务条件：非name 或 name[0] == '\0' 或 strchr(name, '/')；其中各项任一成立即触发。 */
    if (!name || name[0] == '\0' || strchr(name, '/'))
    {
        return false;
    }
    /* 生成路径长度，用于当前处理。 */
    int n = snprintf(out, out_size, PROMPT_MOUNT_BASE "%s", name);
    return n > 0 && n < out_size;
}

/**
 * @brief 将提示音载入固定 PSRAM 缓冲并插入同参数静音前导帧。
 * @param path 提示音绝对路径。
 * @return 成功时返回载入后的有效字节数；读取失败时返回 -1。
 */
static int prompt_load_file(const char *path)
{
    /* 阶段一：一次性读取文件；达到上限时接受截断结果，避免动态扩容。 */
    /* 提示音文件句柄，用于当前处理。 */
    FILE *fp = fopen(path, "rb");
    /* 业务条件：非fp。 */
    if (!fp)
    {
        joyinside_log_warn(TAG, "Prompt file not found: %s", path);
        return -1;
    }
    /* 实际读取字节数，用于当前处理。 */
    int flen = fread(s_prompt.buf, 1, PROMPT_BUF_SIZE, fp);
    fclose(fp);
    /* 业务条件：flen <= 0。 */
    if (flen <= 0)
    {
        return -1;
    }
    /* 业务条件：flen >= PROMPT_BUF_SIZE。 */
    if (flen >= PROMPT_BUF_SIZE)
    {
        joyinside_log_warn(TAG, "Prompt %s >= %d bytes, truncated", path, PROMPT_BUF_SIZE);
    }

    /* 阶段二：跳过文件头杂项，定位首个候选同步字并验证完整 Layer III 帧头。 */
    /* 首个候选帧头偏移，用于当前处理。 */
    int fs = 0;
    while (fs < flen - 1 && !(s_prompt.buf[fs] == 0xFF && (s_prompt.buf[fs + 1] & 0xE0) == 0xE0))
    {
        fs++;
    }
    /* MP3 单帧长度，用于当前处理。 */
    int frame_len = fs <= flen - 4 ? prompt_mp3_frame_len(s_prompt.buf + fs) : 0;
    /* 业务条件：frame_len <= 0。 */
    if (frame_len <= 0)
    {
        return flen;
    }
    /* 静音前导总长度，用于当前处理。 */
    int silence_len = frame_len * PROMPT_SILENCE_FRAMES;
    /* 业务条件：flen + silence_len > PROMPT_BUF_SIZE。 */
    if (flen + silence_len > PROMPT_BUF_SIZE)
    {
        return flen;
    }

    /* 阶段三：为静音帧腾出空间，复用真实帧头保持解码参数一致，负载清零。 */
    /* 首帧头副本，用于构造同参数静音帧。 */
    uint8_t header[4];
    memcpy(header, s_prompt.buf + fs, sizeof(header));
    memmove(s_prompt.buf + fs + silence_len, s_prompt.buf + fs, flen - fs);
    /* i 表示当前构造的静音帧序号。 */
    for (int i = 0; i < PROMPT_SILENCE_FRAMES; i++)
    {
        /* 当前静音帧地址，用于当前处理。 */
        uint8_t *frame = s_prompt.buf + fs + i * frame_len;
        memcpy(frame, header, sizeof(header));
        memset(frame + sizeof(header), 0, frame_len - sizeof(header));
    }
    return flen + silence_len;
}

/**
 * @brief 将请求加入当前有声书接管批次。
 * @param req 待登记的提示音请求。
 * @return 成功加入活动批次返回 true，否则返回 false。
 */
static bool prompt_takeover_join(prompt_request_t *req)
{
    xSemaphoreTake(s_prompt.arb_mutex, portMAX_DELAY);
    /* 是否加入活动接管批次，用于当前处理。 */
    bool joined = s_prompt.takeover_active != 0;
    /* 业务条件：joined。 */
    if (joined)
    {
        req->took_book = true;
        req->takeover_id = s_prompt.takeover_active;
        s_prompt.takeover_pending++;
    }
    xSemaphoreGive(s_prompt.arb_mutex);
    return joined;
}

/**
 * @brief 为首个抢占书流的提示音创建新接管批次，并把当前请求记为批次首项。
 * @param req 提示音请求。
 * @return 创建新批次时返回 true；已有活动批次时返回 false。
 */
static bool prompt_takeover_begin(prompt_request_t *req)
{
    xSemaphoreTake(s_prompt.arb_mutex, portMAX_DELAY);
    /* 是否创建接管批次，用于当前处理。 */
    bool begun = s_prompt.takeover_active == 0;
    /* 业务条件：begun。 */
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

/**
 * @brief 统一结算提示音终态。
 * @param req 提示音请求。
 * @param reason 结束或超时原因。
 * @return 无返回值。
 */
static void prompt_notify_done(const prompt_request_t *req, drv_us673_prompt_done_reason_t reason)
{
    /* 是否通知接管结束，用于当前处理。 */
    bool notify = false;
    /* 是否全部请求空闲，用于当前处理。 */
    bool idle = false;
    xSemaphoreTake(s_prompt.arb_mutex, portMAX_DELAY);
    /* 业务条件：req->took_book 且 req->takeover_id 非= 0 且 req->takeover_id == s_prompt.takeover_active；其中各项均成立才触发。 */
    if (req->took_book && req->takeover_id != 0 && req->takeover_id == s_prompt.takeover_active)
    {
        /* 业务条件：s_prompt.takeover_pending > 0。 */
        if (s_prompt.takeover_pending > 0)
        {
            s_prompt.takeover_pending--;
        }
        /* 业务条件：s_prompt.takeover_pending == 0。 */
        if (s_prompt.takeover_pending == 0)
        {
            s_prompt.takeover_active = 0;
            notify = true;
        }
    }
    /* 业务条件：s_prompt.pending > 0。 */
    if (s_prompt.pending > 0)
    {
        s_prompt.pending--;
        idle = s_prompt.pending == 0;
    }
    xSemaphoreGive(s_prompt.arb_mutex);
    /* 业务条件：notify 且 s_prompt.done_cb；其中各项均成立才触发。 */
    if (notify && s_prompt.done_cb)
    {
        s_prompt.done_cb(true, reason, s_prompt.cb_ctx);
    }
    /* 业务条件：idle。 */
    if (idle)
    {
        xSemaphoreGive(s_prompt.idle_sem);
    }
}

/**
 * @brief 注册提示音接管兼容回调、终态回调及其共享上下文。
 * @param takeover 接管兼容回调。
 * @param done 终态回调。
 * @param ctx 回调上下文。
 * @return 无返回值。
 */
void drv_us673_set_prompt_callbacks(drv_us673_prompt_takeover_cb_t takeover, drv_us673_prompt_done_cb_t done, void *ctx)
{
    /* takeover保持兼容，当前提示音路径不主动调用。 */
    s_prompt.takeover_cb = takeover;
    s_prompt.done_cb = done;
    s_prompt.cb_ctx = ctx;
}

/**
 * @brief 从业务线程校验并提交提示音播放请求。
 * @param name 提示音文件名。
 * @return 请求成功入队返回 true，否则返回 false。
 */
bool drv_us673_play_prompt(const char *name)
{
    /* 业务条件：非us673_running()。 */
    if (!us673_running())
    {
        return false;
    }
    /* 业务条件：drv_us673_is_ota_running()。 */
    if (drv_us673_is_ota_running())
    {
        joyinside_log_warn(TAG, "OTA in progress, dropping prompt: %s", name ? name : "(null)");
        return false;
    }

    /* 当前提示音请求，用于当前处理。 */
    prompt_request_t req =
    {
        0
    };
    /* 业务条件：非prompt_name_to_path(name, req.path, sizeof(req.path))。 */
    if (!prompt_name_to_path(name, req.path, sizeof(req.path)))
    {
        joyinside_log_warn(TAG, "Play prompt: bad name %s", name ? name : "(null)");
        return false;
    }
    /* 是否加入活动接管批次，用于当前处理。 */
    bool joined = prompt_takeover_join(&req);
    /* 业务条件：非joined 且 drv_us673_book_owns_player() 且 非prompt_takeover_begin(&req)；其中各项均成立才触发。 */
    if (!joined && drv_us673_book_owns_player() && !prompt_takeover_begin(&req))
    {
        (void)prompt_takeover_join(&req);
    }
    /* 业务条件：drv_us673_is_ota_running()。 */
    if (drv_us673_is_ota_running())
    {
        joyinside_log_warn(TAG, "OTA started while queuing prompt, dropped %s", req.path);
        prompt_notify_done(&req, DRV_US673_PROMPT_DONE_CANCELED);
        return false;
    }

    req.owner_gen = play_owner_generation();
    xSemaphoreTake(s_prompt.arb_mutex, portMAX_DELAY);
    /* 计数增加前是否空闲，用于当前处理。 */
    bool was_idle = s_prompt.pending == 0;
    s_prompt.pending++;
    /* 业务条件：was_idle。 */
    if (was_idle)
    {
        xSemaphoreTake(s_prompt.idle_sem, 0);
    }
    xSemaphoreGive(s_prompt.arb_mutex);
    /* 业务条件：非us673_play_prompt_enqueue((const uint8_t *)&req, sizeof(req))。 */
    if (!us673_play_prompt_enqueue((const uint8_t *)&req, sizeof(req)))
    {
        joyinside_log_warn(TAG, "Play prompt: engine queue full, dropped %s", req.path);
        prompt_notify_done(&req, DRV_US673_PROMPT_DONE_CANCELED);
        return false;
    }
    return true;
}

/**
 * @brief 阻塞等待全部已受理提示音进入终态；循环复查 pending 以容忍旧信号和并发提交。
 * @param timeout_ms 最长等待毫秒数。
 * @return 全部请求在期限内结束时返回 true，否则返回 false。
 */
bool drv_us673_wait_prompts_idle(uint32_t timeout_ms)
{
    /* 业务条件：非us673_running() 或 非s_prompt.arb_mutex 或 非s_prompt.idle_sem；其中各项任一成立即触发。 */
    if (!us673_running() || !s_prompt.arb_mutex || !s_prompt.idle_sem)
    {
        return false;
    }
    /* 等待开始节拍，用于当前处理。 */
    TickType_t started = xTaskGetTickCount();
    /* 等待超时节拍，用于当前处理。 */
    TickType_t timeout = pdMS_TO_TICKS(timeout_ms);
    for (;;)
    {
        xSemaphoreTake(s_prompt.arb_mutex, portMAX_DELAY);
        /* 是否全部请求空闲，用于当前处理。 */
        bool idle = s_prompt.pending == 0;
        xSemaphoreGive(s_prompt.arb_mutex);
        /* 业务条件：idle。 */
        if (idle)
        {
            return true;
        }
        /* 已等待节拍，用于当前处理。 */
        TickType_t elapsed = xTaskGetTickCount() - started;
        /* 业务条件：elapsed >= timeout 或 xSemaphoreTake(s_prompt.idle_sem, timeout - elapsed) 非= pdTRUE；其中各项任一成立即触发。 */
        if (elapsed >= timeout || xSemaphoreTake(s_prompt.idle_sem, timeout - elapsed) != pdTRUE)
        {
            return false;
        }
    }
}

/**
 * @brief 当前提示音忙时把请求追加到 play_engine 私有延后环；满时由调用者取消结算。
 * @param req 提示音请求。
 * @return 入环成功返回 true；延后环已满时返回 false。
 */
static bool prompt_defer(const prompt_request_t *req)
{
    /* 业务条件：s_prompt.deferred_count >= PROMPT_DEFERRED_MAX。 */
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

/**
 * @brief 在 play_engine 中启动一个提示音请求。
 * @param req 提示音请求。
 * @return 无返回值。
 */
static void prompt_begin(const prompt_request_t *req)
{
    /* 业务条件：req->owner_gen 非= play_owner_generation()。 */
    if (req->owner_gen != play_owner_generation())
    {
        joyinside_log_info(TAG, "Prompt canceled before start: %s", req->path);
        prompt_notify_done(req, DRV_US673_PROMPT_DONE_CANCELED);
        return;
    }
    /* 提示音有效长度，用于当前处理。 */
    int len = prompt_load_file(req->path);
    /* 业务条件：len <= 0。 */
    if (len <= 0)
    {
        prompt_notify_done(req, DRV_US673_PROMPT_DONE_FAILED);
        return;
    }
    /* 业务条件：req->owner_gen 非= play_owner_generation()。 */
    if (req->owner_gen != play_owner_generation())
    {
        joyinside_log_info(TAG, "Prompt canceled while loading: %s", req->path);
        prompt_notify_done(req, DRV_US673_PROMPT_DONE_CANCELED);
        return;
    }

    /* 是否恢复书流，用于当前处理。 */
    bool resume_book = false;
    /* 业务条件：非us673_play_prompt_prepare(req->owner_gen, req->took_book, &resume_book)。 */
    if (!us673_play_prompt_prepare(req->owner_gen, req->took_book, &resume_book))
    {
        prompt_notify_done(req, DRV_US673_PROMPT_DONE_CANCELED);
        return;
    }
    /* 业务条件：resume_book。 */
    if (resume_book)
    {
        s_prompt.resume_book = true;
    }
    s_prompt.len = len;
    s_prompt.read = 0;
    s_prompt.request = *req;
    joyinside_log_info(TAG, "Prompt play: %s (%d bytes)", req->path, len);
    prompt_stage_set(PST_STOPPING);
    /* 绑定播放器代际的发送选项，用于当前处理。 */
    cias_send_options_t options =
    {
        .owner_fixed = true,
        .owner_gen = req->owner_gen,
    };
    /* 业务条件：非cias_send(BYLE_CODEC_INTERRUPT_TTS_PLAY, DEF_FILL, 0, NULL, &options)。 */
    if (!cias_send(BYLE_CODEC_INTERRUPT_TTS_PLAY, DEF_FILL, 0, NULL, &options))
    {
        joyinside_log_warn(TAG, "Prompt stop control queue full: %s", req->path);
    }
}

/**
 * @brief 按 FIFO 取出延后请求；跳过在启动检查中已取消的项，直到真正启动一项或队列为空。
 * @return 成功启动后继请求时返回 true；队列耗尽时返回 false。
 */
static bool prompt_start_next(void)
{
    while (s_prompt.deferred_count > 0)
    {
        /* 当前出队请求，用于当前处理。 */
        prompt_request_t next = s_prompt.deferred[s_prompt.deferred_head];
        s_prompt.deferred_head = (s_prompt.deferred_head + 1) % PROMPT_DEFERRED_MAX;
        s_prompt.deferred_count--;
        prompt_begin(&next);
        /* 业务条件：s_prompt.stage 非= PST_IDLE。 */
        if (s_prompt.stage != PST_IDLE)
        {
            return true;
        }
    }
    return false;
}

/**
 * @brief 逐项取消并结算全部延后请求，最后复位延后环游标。
 * @return 无返回值。
 */
static void prompt_cancel_deferred(void)
{
    while (s_prompt.deferred_count > 0)
    {
        /* 当前提示音请求，用于当前处理。 */
        prompt_request_t req = s_prompt.deferred[s_prompt.deferred_head];
        s_prompt.deferred_head = (s_prompt.deferred_head + 1) % PROMPT_DEFERRED_MAX;
        s_prompt.deferred_count--;
        prompt_notify_done(&req, DRV_US673_PROMPT_DONE_CANCELED);
    }
    s_prompt.deferred_head = 0;
    s_prompt.deferred_tail = 0;
}

/**
 * @brief 返回提示音状态机是否持有当前请求。
 * @return true 表示状态机正在处理请求，false 表示空闲。
 */
bool us673_prompt_active(void)
{
    return s_prompt.stage != PST_IDLE;
}

/**
 * @brief 返回当前是否正在等待旧播放停止或提示音播放完成的 0x020D。
 * @return true 表示正在等待结束事件，false 表示处于其他阶段。
 */
bool us673_prompt_waiting_end(void)
{
    return s_prompt.stage == PST_STOPPING || s_prompt.stage == PST_DRAINING;
}

/**
 * @brief 标记提示音批次结束后继续原云音频流。
 * @return 无返回值。
 */
void us673_prompt_mark_follow_feed(void)
{
    s_prompt.follow_feed = true;
}

/**
 * @brief 清除书流恢复和云流续播标记，隔离前一播放轮次。
 * @return 无返回值。
 */
void us673_prompt_clear_continuation(void)
{
    s_prompt.resume_book = false;
    s_prompt.follow_feed = false;
}

/**
 * @brief 在 play_engine 中消费序列化请求：空闲时立即启动，忙时入延后环，满则取消结算。
 * @param data 序列化请求数据。
 * @param len 请求数据长度。
 * @return 无返回值。
 */
void us673_prompt_engine_request(const uint8_t *data, uint16_t len)
{
    /* 业务条件：非data 或 len 非= sizeof(prompt_request_t)；其中各项任一成立即触发。 */
    if (!data || len != sizeof(prompt_request_t))
    {
        return;
    }
    /* 当前提示音请求，用于当前处理。 */
    const prompt_request_t *req = (const prompt_request_t *)data;
    /* 业务条件：非us673_prompt_active()。 */
    if (!us673_prompt_active())
    {
        prompt_begin(req);
    }
    /* 业务条件：非prompt_defer(req)。 */
    else if (!prompt_defer(req))
    {
        prompt_notify_done(req, DRV_US673_PROMPT_DONE_CANCELED);
    }
}

/**
 * @brief 处理 US673 的 GET 请求并推进供数状态机。
 * @return true 表示事件已由提示音流程处理，false 表示当前无提示音请求。
 */
bool us673_prompt_on_get(void)
{
    /* 业务条件：非us673_prompt_active()。 */
    if (!us673_prompt_active())
    {
        return false;
    }
    /* 业务条件：s_prompt.stage == PST_STARTING。 */
    if (s_prompt.stage == PST_STARTING)
    {
        prompt_stage_set(PST_FEEDING);
    }
    /* 业务条件：s_prompt.stage 非= PST_FEEDING。 */
    if (s_prompt.stage != PST_FEEDING)
    {
        return true;
    }

    /* 尚未发送字节数，用于当前处理。 */
    int remain = s_prompt.len - s_prompt.read;
    /* 业务条件：remain > 0。 */
    if (remain > 0)
    {
        /* 本次发送字节数，用于当前处理。 */
        int send_len = remain > CIAS_MAX_DATA_LEN ? CIAS_MAX_DATA_LEN : remain;
        /* 业务条件：非us673_play_prompt_send_chunk(s_prompt.buf + s_prompt.read, send_len)。 */
        if (!us673_play_prompt_send_chunk(s_prompt.buf + s_prompt.read, send_len))
        {
            return true;
        }
        s_prompt.read += send_len;
        /* 业务条件：s_prompt.read < s_prompt.len。 */
        if (s_prompt.read < s_prompt.len)
        {
            return true;
        }
    }
    /* 业务条件：us673_play_prompt_send_end()。 */
    if (us673_play_prompt_send_end())
    {
        prompt_stage_set(PST_DRAINING);
    }
    return true;
}

/**
 * @brief 处理 US673 的播放结束通知。
 * @return true 表示事件已由提示音流程处理，false 表示当前处于空闲阶段。
 */
bool us673_prompt_on_tts_end(void)
{
    /* 业务条件：s_prompt.stage == PST_STOPPING。 */
    if (s_prompt.stage == PST_STOPPING)
    {
        prompt_stage_set(PST_STARTING);
        s_prompt.start_attempts = 0;
        /* 绑定播放器代际的发送选项，用于当前处理。 */
        cias_send_options_t options =
        {
            .owner_fixed = true,
            .owner_gen = s_prompt.request.owner_gen,
        };
        /* 业务条件：非cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL, &options)。 */
        if (!cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL, &options))
        {
            joyinside_log_warn(TAG, "Prompt START control queue full: %s", s_prompt.request.path);
        }
        return true;
    }
    /* 业务条件：s_prompt.stage == PST_IDLE。 */
    if (s_prompt.stage == PST_IDLE)
    {
        return false;
    }
    /* 业务条件：s_prompt.stage 非= PST_DRAINING。 */
    if (s_prompt.stage != PST_DRAINING)
    {
        return true;
    }

    prompt_stage_set(PST_IDLE);
    s_prompt.len = 0;
    s_prompt.read = 0;
    us673_play_prompt_drained();
    /* 保持旧顺序：先结算通知，再启动后继或恢复。 */
    prompt_notify_done(&s_prompt.request, DRV_US673_PROMPT_DONE_PLAYED);
    /* 业务条件：非prompt_start_next()。 */
    if (!prompt_start_next())
    {
        us673_play_prompt_complete(s_prompt.resume_book, s_prompt.follow_feed);
        s_prompt.resume_book = false;
        s_prompt.follow_feed = false;
    }
    return true;
}

/**
 * @brief 取消当前及全部延后提示音，并清空数据和续播状态。
 * @return 无返回值。
 */
void us673_prompt_cancel_all(void)
{
    /* 业务条件：us673_prompt_active()。 */
    if (us673_prompt_active())
    {
        prompt_notify_done(&s_prompt.request, DRV_US673_PROMPT_DONE_CANCELED);
        prompt_stage_set(PST_IDLE);
    }
    prompt_cancel_deferred();
    s_prompt.len = 0;
    s_prompt.read = 0;
    s_prompt.resume_book = false;
    s_prompt.follow_feed = false;
}

/**
 * @brief 收敛任一阶段超时：通知播放核心做恢复，失败结算当前请求，再尝试后继。
 * @param reason 结束或超时原因。
 * @param reset_ring 是否重置播放环。
 * @return 无返回值。
 */
static void prompt_timeout_finish(const char *reason, bool reset_ring)
{
    us673_play_prompt_timeout(reason);
    s_prompt.len = 0;
    s_prompt.read = 0;
    prompt_stage_set(PST_IDLE);
    /* 超时同样先结算通知，再启动后继或恢复。 */
    prompt_notify_done(&s_prompt.request, DRV_US673_PROMPT_DONE_FAILED);
    /* 业务条件：非prompt_start_next()。 */
    if (!prompt_start_next())
    {
        us673_play_prompt_failed(s_prompt.resume_book, reset_ring);
        s_prompt.resume_book = false;
        s_prompt.follow_feed = false;
    }
}

/**
 * @brief 周期检查提示音状态机超时并执行对应恢复。
 * @return 无返回值。
 *
 * STOPPING 等旧流结束确认；STARTING 等首个 GET，超时会重新发送 START 且总尝试次数受限；
 * DRAINING 等提示音播放完成。FEEDING 的节奏由 GET 驱动，不使用墙钟超时。
 */
void us673_prompt_tick(void)
{
    /* 业务条件：非us673_prompt_active()。 */
    if (!us673_prompt_active())
    {
        return;
    }
    /* 当前阶段持续毫秒数，用于当前处理。 */
    int64_t elapsed_ms = (esp_timer_get_time() - s_prompt.stage_since) / 1000;
    switch (s_prompt.stage)
    {
    case PST_STOPPING:
        /* 业务条件：elapsed_ms >= PROMPT_STOP_WAIT_MS。 */
        if (elapsed_ms >= PROMPT_STOP_WAIT_MS)
        {
            prompt_timeout_finish("prompt stop confirm timeout", false);
        }
        break;
    case PST_STARTING:
        /* 业务条件：elapsed_ms >= PROMPT_START_GET_WAIT_MS。 */
        if (elapsed_ms >= PROMPT_START_GET_WAIT_MS)
        {
            /* 业务条件：++s_prompt.start_attempts < PROMPT_START_RETRY。 */
            if (++s_prompt.start_attempts < PROMPT_START_RETRY)
            {
                prompt_stage_set(PST_STARTING);
                /* 绑定播放器代际的发送选项，用于当前处理。 */
                cias_send_options_t options =
                {
                    .owner_fixed = true,
                    .owner_gen = s_prompt.request.owner_gen,
                };
                /* 业务条件：非cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL, &options)。 */
                if (!cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL, &options))
                {
                    joyinside_log_warn(TAG, "Prompt START control queue full: %s", s_prompt.request.path);
                }
            }
            /* 业务条件：前述条件均不成立。 */
            else
            {
                joyinside_log_warn(TAG, "Prompt START never got GET, US673 declined; back to IDLE");
                prompt_timeout_finish(NULL, true);
            }
        }
        break;
    case PST_DRAINING:
        /* 业务条件：elapsed_ms >= PROMPT_DRAIN_WAIT_MS。 */
        if (elapsed_ms >= PROMPT_DRAIN_WAIT_MS)
        {
            prompt_timeout_finish("prompt play-done timeout", false);
        }
        break;
    default:
        break;
    }
}

/**
 * @brief 初始化提示音状态、PSRAM 文件缓冲、仲裁互斥锁和空闲信号量。
 * @return ESP_OK 表示初始化成功；ESP_ERR_NO_MEM 表示资源创建失败。
 */
esp_err_t us673_prompt_init(void)
{
    memset(&s_prompt, 0, sizeof(s_prompt));
    s_prompt.buf = app_mem_alloc_psram(PROMPT_BUF_SIZE);
    s_prompt.arb_mutex = xSemaphoreCreateMutex();
    s_prompt.idle_sem = xSemaphoreCreateBinary();
    /* 业务条件：非s_prompt.buf 或 非s_prompt.arb_mutex 或 非s_prompt.idle_sem；其中各项任一成立即触发。 */
    if (!s_prompt.buf || !s_prompt.arb_mutex || !s_prompt.idle_sem)
    {
        us673_prompt_deinit();
        return ESP_ERR_NO_MEM;
    }
    app_mem_pool_register("us673_prompt_buf", s_prompt.buf, PROMPT_BUF_SIZE);
    return ESP_OK;
}

/**
 * @brief 释放提示音同步原语和 PSRAM 缓冲；允许部分初始化失败后安全调用。
 * @return 无返回值。
 */
void us673_prompt_deinit(void)
{
    /* 业务条件：s_prompt.idle_sem。 */
    if (s_prompt.idle_sem)
    {
        vSemaphoreDelete(s_prompt.idle_sem);
        s_prompt.idle_sem = NULL;
    }
    /* 业务条件：s_prompt.arb_mutex。 */
    if (s_prompt.arb_mutex)
    {
        vSemaphoreDelete(s_prompt.arb_mutex);
        s_prompt.arb_mutex = NULL;
    }
    /* 业务条件：s_prompt.buf。 */
    if (s_prompt.buf)
    {
        app_mem_free(s_prompt.buf);
        s_prompt.buf = NULL;
    }
}
