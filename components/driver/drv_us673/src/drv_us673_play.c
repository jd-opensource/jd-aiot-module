/* ========================= US673 播放引擎框架卡 =========================
 * 职责：下行音频的唯一所有者。云端 TTS、有声书、提示音、产测和声学测试都先变成
 *       播放消息，再由 play_engine 单任务串行改共享播放器，避免环形缓冲、所有权
 *       代次和超时恢复被多个调用线程同时改。
 *
 *   来源（入口 6）                本模块链路                        去向（出口 5）
 * (1) 云端 TTS ─► drv_us673_play_feed ─► PM_FEED ─► play_data_write ─► 播放环
 * (2) 有声书   ─► us673_play_book_post_feed ─► PM_FEED ─► play_data_write ─► 播放环
 * (3) 0x020A GET ─► engine_on_get ─► play_serve_get_locked ─► 0x020B 数据帧
 * (4) 0x020D 确认 ─► engine_on_tts_end ─[本轮结束]─► s_cb.on_reply_finished
 * (5) 播放控制 ─► engine_ctrl ─┬─► 书流模块
 *                             ├─► 提示音模块
 *                             └─► 产测模块
 * (6) 看门狗/预缓冲定时器 ─► engine_post ─► PC_DRAIN_TIMEOUT 或 PM_GET ─► 本轮复位
 *
 * [前置条件] 播放环与消息队列已创建；OTA 独占设备期间除 OTA 启动外一律拒绝控制。
 * 时序：GET ─[有数据]─► 0x020B ─[环空且本轮已结束]─► 0x020D ─[对端确认]─► 上层回调。
 * 文件职责：drv_us673_play.c 共享播放器与消息串行；drv_us673_book.c 书流下载与欠载；
 *           drv_us673_prompt.c 提示音抢占；drv_us673_factory.c 产测音频。
 * ====================================================================== */

/* ── 消息目录：play_engine_task 按消息类型分派 ─────────────────────────────
 * PM_GET       → engine_on_get()                 对端要下一块播放数据
 * PM_TTS_END   → engine_on_tts_end()             对端确认本轮播放结束
 * PM_FEED      → engine_feed()                   写入一块音频数据
 * PM_CTRL      → engine_ctrl()                   执行一项播放控制
 * PM_PROMPT    → us673_prompt_engine_request()   提交一项本地提示音请求
 *
 * ── 控制码目录：engine_ctrl 按控制码分派，顺序同 drv_us673.h 的 PC_* 定义 ──
 * PC_SET_BOOK           → ctrl_set_book()           进入或退出有声书数据源
 * PC_RESET_OWNER        → ctrl_reset_owner()        递增所有权代次，清掉旧轮次
 * PC_PLAY_END           → ctrl_play_end()           结束当前云播放轮次
 * PC_PLAY_RESET         → ctrl_play_reset()         清空仍属于当前所有者的缓冲
 * PC_FORCE_END          → ctrl_force_end()          同步强制结束有声书轮次
 * PC_ARM_FOLLOWUP       → ctrl_arm_followup()       记住书结束后要免唤醒追问
 * PC_CLEAR_FOLLOWUP     → ctrl_clear_followup()     取消书结束后的追问
 * PC_UPLINK_BEGIN       → ctrl_uplink_begin()       进入半双工，禁止普通上行
 * PC_UPLINK_CLEAR       → ctrl_uplink_clear()       结束半双工，允许普通上行
 * PC_REPLY_ALL_SENT     → ctrl_reply_all_sent()     普通 TTS 已全部入队
 * PC_BOOK_ALL_SENT      → ctrl_book_all_sent()      书流章节数据已全部入队
 * PC_SET_PREBUF         → ctrl_set_prebuf()         更新书流起播预缓冲门限
 * PC_RECOVER            → ctrl_recover()            同步重建书流播放轮次
 * PC_DRAIN_TIMEOUT      → ctrl_drain_timeout()      结束等待看门狗到期
 * PC_OTA_BEGIN          → ctrl_ota_begin()          清空播放并进入 OTA 静默
 * PC_FACTORY_APPLY      → ctrl_factory_apply()      切换产测音频模式
 * PC_TEST_PCM_START     → ctrl_test_pcm_start()     切 PCM 解码并启动测试播放
 * PC_TEST_PCM_FINISH    → ctrl_test_pcm_finish()    测试数据已全部入队
 * PC_TEST_PCM_STOP      → ctrl_test_pcm_stop()      中断测试播放并恢复 MP3
 * PC_TEST_LOCAL_RESET   → ctrl_test_local_reset()   只清本地测试播放状态
 */

#include "drv_us673.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"

#include "joyinside_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"

#include "app_mem.h"
#include "app_task.h"
#include "app_task_prio.h"

/* 播放队列深度、数据来源标志、各类等待时限和声学测试参数。 */
#define PLAY_MSG_QUEUE_LEN         16       /* 播放引擎队列最多缓存的消息数 */
#define PLAY_FEED_BOOK             0x01     /* PM_FEED 数据来自有声书 */
#define PLAY_FEED_FACTORY          0x02     /* PM_FEED 数据来自产测回环 */
#define PLAY_FEED_TEST             0x04     /* PM_FEED 数据来自声学测试 WAV */
#define PLAY_START_TRACE_US        3000000  /* 书流起播后的取数链跟踪窗口，单位微秒 */
#define PLAY_RETRY_DELAY_US        200000   /* 发送拥塞后重发 GET 的延时，单位微秒 */
#define PLAY_ENGINE_IDLE_MS        20       /* 播放任务等消息的最长间隔，空闲时推进提示音超时 */
#define PLAY_POST_WAIT_MS          20       /* 书流与产测消息进播放队列的最长等待 */
#define PLAY_CTRL_POST_WAIT_MS     100      /* 同步控制进播放队列的最长等待 */
#define PLAY_TEST_FEED_WAIT_MS     100      /* 声学测试数据进播放队列的最长等待 */
#define PLAY_CTRL_CIAS_WAIT_MS     100      /* 控制帧进 CIAS TX 队列的最长等待 */
#define PLAY_TEST_START_TIMEOUT_MS 1500     /* 声学测试起播的同步等待上限 */
#define PLAY_TEST_DONE_POLL_MS     20       /* 等待声学测试播放结束的轮询间隔 */
#define PLAY_DEC_CFG_LEN           12       /* PCM 解码配置帧长度，单位字节 */
#define PLAY_TEST_PCM_RATE_HZ      16000    /* 声学测试 PCM 采样率，单位赫兹 */

/* 播放来源；只有 play_engine 任务会改。 */
typedef enum
{
    PLAY_IDLE = 0,                          /* 播放器空闲，当前没有下行音源 */
    PLAY_CLOUD,                             /* 正在播放云端 TTS 或有声书流 */
    PLAY_PROMPT,                            /* 正在播放本地提示音 */
    PLAY_TEST,                              /* 正在播放声学测试 PCM */
    PLAY_TEST_STOPPING,                     /* 测试播放已有唯一结束确认在途，等 0x020D 完成停止 */
} play_state_t;

/* 播放引擎消息类型；所有共享播放状态只在 play_engine 任务里改。 */
enum
{
    PM_GET = 1,                             /* US673 请求下一块播放数据 */
    PM_TTS_END,                             /* US673 确认当前播放已经结束 */
    PM_FEED,                                /* 向播放环写入一块有界音频数据 */
    PM_CTRL,                                /* 执行一项 PC_* 播放控制 */
    PM_PROMPT,                              /* 提交一项本地提示音请求 */
};

/* 本轮要发给 US673 的一帧；数据帧与结束帧互斥，只会有一个成立。 */
typedef struct
{
    int  len;                               /* 数据帧字节数，0 表示本轮没有数据帧 */
    bool send_end;                          /* true 表示本轮要发结束帧 */
} stream_frame_t;

/* 本次 0x020D 结束确认对应的播放来源快照。 */
typedef struct
{
    bool     cloud_done;                    /* 本次确认是否结束云播放 */
    bool     test_stopping;                 /* 是否在等显式停止确认 */
    bool     test_done;                     /* 是否结束声学测试播放 */
    uint32_t stop_request;                  /* 待确认的停止请求序号，非停止时按 0 处理 */
} tts_end_target_t;

/* 一条播放消息。数据内嵌在消息里，生产者返回后不再依赖原始缓冲区；
 * 代价是队列项较大，换来的是跨任务没有悬空指针。 */
typedef struct
{
    uint8_t type;                           /* PM_* 消息类型 */
    uint16_t len;                           /* data 有效长度，单位字节 */
    uint16_t ctrl;                          /* PC_* 控制码或数据来源标志 */
    uint32_t arg;                           /* 控制参数或所有权代次 */
    uint32_t sync_id;                       /* 同步控制请求序号 */
    uint8_t data[PLAY_DATA_MAX_LEN];        /* 播放数据或提示音请求 */
} play_msg_t;

static const char *TAG = "us673_play";      /* 播放模块日志标签 */

/* 声学测试播放的同步块：PLAY_TEST 和 active 只由 play_engine 任务写。服务下载
 * 任务用 control_lock 串行发同步控制，request/ack 防止超时后的旧完成配到新请求。 */
static struct
{
    SemaphoreHandle_t done;                 /* 播放任务做完同步控制后释放 */
    SemaphoreHandle_t control_lock;         /* 串行化启动、停止和本地复位调用 */
    volatile esp_err_t result;              /* 已确认控制操作的执行结果 */
    volatile bool active;                   /* 测试播放是否仍在进行的只读快照 */
    volatile uint32_t request;              /* 最近提交的同步请求序号 */
    volatile uint32_t ack;                  /* 最近完成的同步请求序号 */
    uint32_t stop_request;                  /* 正在等待结束确认的停止请求序号 */
} s_test_play;

/* 播放引擎唯一共享上下文；除查询类接口外只有 play_engine 任务读写。 */
static struct
{
    QueueHandle_t msg_queue;                /* 播放消息队列 */
    volatile play_state_t state;            /* 当前播放来源 */
    volatile uint32_t owner_gen;            /* 播放器所有权代次 */
    bool started;                           /* 已发送播放启动命令 */
    volatile uint32_t round_gen;            /* 当前轮次代次 */
    struct
    {
        uint8_t *buf;                       /* 播放环形缓冲 */
        int head;                           /* 写入位置 */
        int tail;                           /* 读取位置 */
        volatile int used;                  /* 已缓存字节数 */
    } ring;
    uint8_t *send_scratch;                  /* 单次 CIAS 响应缓冲 */
    TaskHandle_t task;                      /* 唯一播放引擎任务 */
    struct
    {
        int in;                             /* 本轮写入字节数 */
        int out;                            /* 本轮发送字节数 */
        int drops;                          /* 本轮丢弃字节数 */
    } stat;
    struct
    {
        int no_ack;                         /* 连续确认超时次数 */
        bool reported;                      /* 已经上报过卡死 */
    } hang;
    struct
    {
        int64_t until_us;                   /* 起播跟踪窗口的截止时刻，0 表示不在跟踪 */
        int get;                            /* 窗口内收到的 0x020A 次数 */
        int out;                            /* 窗口内成功发出的 0x020B 帧数 */
        int fail;                           /* 窗口内 0x020B 发送失败次数 */
    } trace;
    esp_timer_handle_t drain_wdt;           /* 云播放结束等待看门狗 */
    int64_t drain_wdt_deadline_us;          /* 本次启动的到期时刻；0 表示没启动 */
    esp_timer_handle_t prebuf_timer;        /* 书流预缓冲定时器 */
    struct
    {
        bool tts_done;                      /* 本轮的音频数据已全部写完 */
        bool end_sent;                      /* 已发送播放结束帧 */
        bool parked_get;                    /* 有 GET 暂存，等下一帧数据 */
        bool hd_block;                      /* 半双工回复阶段，禁止普通上行 */
    } stream;
} s_play;

/* ── 1 工具与小动作 ──────────────────────────────────────────────────────────── */

/* 控制码是不是声学测试的四项同步控制之一。 */
static bool is_test_play_ctrl(uint16_t ctrl)
{
    return ctrl == PC_TEST_PCM_START || ctrl == PC_TEST_PCM_FINISH ||
           ctrl == PC_TEST_PCM_STOP || ctrl == PC_TEST_LOCAL_RESET;
}

/* 判断一块下行数据是否允许写入播放环。 */
static bool is_play_data_acceptable(int len, bool require_book)
{
    /* 条件一：播放环未分配；条件二：数据长度非正；条件三：长度超过单条消息容量。 */
    if (!s_play.ring.buf || len <= 0 || len > PLAY_DATA_MAX_LEN)
    {
        return false;
    }
    /* 条件：OTA 正在独占设备。 */
    if (drv_us673_is_ota_running())
    {
        return false;
    }
    /* 条件一：本数据要求书流所有权；条件二：当前并不是有声书。 */
    if (require_book && !drv_us673_is_book())
    {
        return false;
    }
    return true;
}

/* 判断云播放轮次是否真被最近一次启动的看门狗判为卡死。 */
static bool is_drain_wdt_expired_for_cloud(void)
{
    /* 条件一：当前仍为云播放轮次；条件二：看门狗确实启动过。 */
    if (s_play.state != PLAY_CLOUD || s_play.drain_wdt_deadline_us == 0)
    {
        return false;
    }
    /* 迟到的超时消息会被续期或换轮改写后的到期时刻挡掉。 */
    return esp_timer_get_time() >= s_play.drain_wdt_deadline_us;
}

/* 回执一项同步控制：先存结果，再让等待者继续。 */
static void test_play_ack(uint32_t request, esp_err_t result)
{
    s_test_play.result = result;
    s_test_play.ack = request;
    xSemaphoreGive(s_test_play.done);
}

/* ── 2 环形缓冲与消息投递 ───────────────────────────────────────────────────────── */

/**
 * @brief 清空播放环的读写游标，不释放底层 PSRAM。
 * @return 无返回值。
 */
static void play_ring_reset(void)
{

    s_play.ring.head = 0;
    s_play.ring.tail = 0;
    s_play.ring.used = 0;
}

/**
 * @brief 将数据追加到播放环；容量不足时先丢弃最旧数据，为新数据腾出空间。
 * @param data 待追加的音频数据地址。
 * @param len 待追加的音频数据字节数。
 * @return 无返回值。
 */
static void play_ring_write(const uint8_t *data, int len)
{

    /* 阶段一：若空间不足，移动读游标丢弃最旧字节并累计溢出次数。 */
    if (s_play.ring.used + len > PLAY_RING_BUF_SIZE)
    {
        int discard = s_play.ring.used + len - PLAY_RING_BUF_SIZE; /* 为新数据腾出的字节数 */
        s_play.ring.tail = (s_play.ring.tail + discard) % PLAY_RING_BUF_SIZE;
        s_play.ring.used -= discard;
        s_play.stat.drops++;
        joyinside_log_warn(TAG, "Play ring overflow, discarded %d bytes", discard);
    }
    /* 阶段二：按环尾边界分一段或两段复制新数据。 */
    int first = PLAY_RING_BUF_SIZE - s_play.ring.head; /* 写游标至环尾的连续空间 */
    /* 条件：写游标后的连续空间足以容纳全部数据。 */
    if (first >= len)
    {
        memcpy(s_play.ring.buf + s_play.ring.head, data, len);
    }
    /* 否则：连续空间不足，数据需要跨越环尾分两段写入。 */
    else
    {
        memcpy(s_play.ring.buf + s_play.ring.head, data, first);
        memcpy(s_play.ring.buf, data + first, len - first);
    }
    /* 阶段三：提交新的写游标和已用字节数。 */
    s_play.ring.head = (s_play.ring.head + len) % PLAY_RING_BUF_SIZE;
    s_play.ring.used += len;
}

/**
 * @brief 在当前读游标之前插入数据；空间不足时保持播放环不变。
 * @param data 待前插的音频数据地址。
 * @param len 待前插的音频数据字节数。
 * @return true 表示前插成功，false 表示参数或容量不足。
 */
static bool play_ring_prepend(const uint8_t *data, int len)
{

    /* 条件一：前插长度非正；条件二：前插后播放环容量不足。 */
    if (len <= 0 || s_play.ring.used + len > PLAY_RING_BUF_SIZE)
    {
        return false;
    }
    int tail = (s_play.ring.tail - len + PLAY_RING_BUF_SIZE) % PLAY_RING_BUF_SIZE; /* 前插后的读游标 */
    int first = PLAY_RING_BUF_SIZE - tail; /* 新读游标至环尾的连续空间 */
    /* 条件：新读游标后的连续空间足以容纳全部前插数据。 */
    if (first >= len)
    {
        memcpy(s_play.ring.buf + tail, data, len);
    }
    /* 否则：前插数据跨越环尾，需要分两段复制。 */
    else
    {
        memcpy(s_play.ring.buf + tail, data, first);
        memcpy(s_play.ring.buf, data + first, len - first);
    }
    s_play.ring.tail = tail;
    s_play.ring.used += len;
    return true;
}

/**
 * @brief 从播放环头部复制至多 max_len 字节，但不移动读游标。
 * @param buf 接收环头数据的缓冲区。
 * @param max_len 允许复制的最大字节数。
 * @return 实际复制的字节数。
 */
static int play_ring_peek(uint8_t *buf, int max_len)
{

    /* 条件：播放环为空，没有可预览数据。 */
    if (s_play.ring.used == 0)
    {
        return 0;
    }
    int read_len = s_play.ring.used > max_len ? max_len : s_play.ring.used; /* 本次实际预览字节数 */
    int first = PLAY_RING_BUF_SIZE - s_play.ring.tail; /* 读游标至环尾的连续数据长度 */
    /* 条件：读游标后的连续数据足以满足本次预览长度。 */
    if (first >= read_len)
    {
        memcpy(buf, s_play.ring.buf + s_play.ring.tail, read_len);
    }
    /* 否则：待读数据跨越环尾，需要分两段复制。 */
    else
    {
        memcpy(buf, s_play.ring.buf + s_play.ring.tail, first);
        memcpy(buf + first, s_play.ring.buf, read_len - first);
    }
    return read_len;
}

/**
 * @brief 从播放环头部丢弃指定字节，并把长度限制在当前有效数据范围内。
 * @param len 请求丢弃的字节数。
 * @return 无返回值。
 */
static void play_ring_drop(int len)
{

    /* 条件：请求丢弃长度超过当前有效数据量。 */
    if (len > s_play.ring.used)
    {
        len = s_play.ring.used;
    }
    s_play.ring.tail = (s_play.ring.tail + len) % PLAY_RING_BUF_SIZE;
    s_play.ring.used -= len;
}

/**
 * @brief 构造播放消息、按上限复制载荷，并在指定时间内投递到唯一播放队列。
 * @param type 播放消息类型。
 * @param ctrl 播放控制码或数据来源标志。
 * @param arg 控制参数或所有权代次。
 * @param data 待复制的消息载荷地址，可为空。
 * @param len 消息载荷字节数。
 * @param wait_ticks 队列投递的最长等待节拍数。
 * @return true 表示消息已入队，false 表示队列不可用或投递失败。
 */
static bool engine_post_wait(uint8_t type,
                             uint16_t ctrl,
                             uint32_t arg,
                             const uint8_t *data,
                             uint16_t len,
                             TickType_t wait_ticks)
{
    /* 条件：播放消息队列尚未创建。 */
    if (!s_play.msg_queue)
    {
        return false;
    }
    /* 待投递的播放消息 */
    play_msg_t msg =
    {
        0
    };
    msg.type = type;
    msg.ctrl = ctrl;
    msg.arg = arg;
    /* 条件一：载荷长度大于零；条件二：载荷地址有效。 */
    if (len > 0 && data)
    {
        uint16_t n = len > PLAY_DATA_MAX_LEN ? PLAY_DATA_MAX_LEN : len; /* 实际复制的受限载荷长度 */
        memcpy(msg.data, data, n);
        msg.len = n;
    }
    return xQueueSend(s_play.msg_queue, &msg, wait_ticks) == pdTRUE;
}

/**
 * @brief 使用零等待策略投递播放消息，队列满时立即返回失败。
 * @param type 播放消息类型。
 * @param ctrl 播放控制码或数据来源标志。
 * @param arg 控制参数或所有权代次。
 * @param data 待复制的消息载荷地址，可为空。
 * @param len 消息载荷字节数。
 * @return true 表示消息立即入队，false 表示队列不可用或已满。
 */
static bool engine_post(uint8_t type, uint16_t ctrl, uint32_t arg, const uint8_t *data,
                        uint16_t len)
{
    return engine_post_wait(type, ctrl, arg, data, len, 0);
}

/* ── 3 共享播放状态与定时器 ──────────────────────────────────────────────────────── */

/**
 * @brief 按指定时限重新启动云播放看门狗，并记录本次到期时刻。
 * @param[in] timeout_us 本次看门狗时限，单位为微秒。
 * @return 无返回值。
 * @note 到期时刻用于在超时消息处理时复核这次启动的看门狗是否确已到期，从而丢弃迟到的陈旧超时。
 */
static void drain_wdt_arm_locked(uint32_t timeout_us)
{

    /* 条件：结束等待看门狗尚未创建。 */
    if (!s_play.drain_wdt)
    {
        return;
    }
    esp_timer_stop(s_play.drain_wdt);
    esp_timer_start_once(s_play.drain_wdt, timeout_us);
    /* 记下这次启动的到期时刻；此后每次续期或切换到新轮都会覆写该值。 */
    s_play.drain_wdt_deadline_us = esp_timer_get_time() + (int64_t)timeout_us;
}

/**
 * @brief 停止云播放结束等待看门狗，并清空这次启动的记录。
 * @return 无返回值。
 * @note 清空到期时刻后，已投递但未处理的超时消息一律视为陈旧，不再复位本轮。
 */
static void drain_wdt_disarm(void)
{

    /* 条件：结束等待看门狗已创建。 */
    if (s_play.drain_wdt)
    {
        esp_timer_stop(s_play.drain_wdt);
    }
    s_play.drain_wdt_deadline_us = 0;
}

/**
 * @brief 启动书流预缓冲最长等待定时器。
 * @return 无返回值。
 */
static void prebuf_timer_arm_locked(void)
{

    /* 条件：预缓冲定时器尚未创建。 */
    if (!s_play.prebuf_timer)
    {
        return;
    }
    esp_timer_stop(s_play.prebuf_timer);
    /* 条件：预缓冲最长等待定时器启动失败。 */
    if (esp_timer_start_once(s_play.prebuf_timer, CIAS_BOOK_PREBUF_MAX_HOLD_US) != ESP_OK)
    {
        joyinside_log_warn(TAG, "Audiobook prebuffer timer start failed");
    }
}

/**
 * @brief 停止书流预缓冲或播放发送重试定时器。
 * @return 无返回值。
 */
static void prebuf_timer_disarm_locked(void)
{

    /* 条件：预缓冲定时器已创建。 */
    if (s_play.prebuf_timer)
    {
        esp_timer_stop(s_play.prebuf_timer);
    }
}

/**
 * @brief 短延时后重新投递 GET，用于 TX 队列拥塞后的发送重试。
 * @return 无返回值。
 */
static void play_retry_arm_locked(void)
{

    /* 条件：复用的预缓冲定时器尚未创建。 */
    if (!s_play.prebuf_timer)
    {
        return;
    }
    esp_timer_stop(s_play.prebuf_timer);
    esp_timer_start_once(s_play.prebuf_timer, PLAY_RETRY_DELAY_US);
}

/* 把共享播放器清回空闲：播放环、两个定时器和流控制标志一起复位。 */
static void play_stream_reset(void)
{
    play_ring_reset();
    drain_wdt_disarm();
    prebuf_timer_disarm_locked();
    s_play.state = PLAY_IDLE;
    s_play.started = false;
    s_play.stream.tts_done = false;
    s_play.stream.end_sent = false;
    s_play.stream.parked_get = false;
}

/**
 * @brief 累计播放确认超时；达到阈值时只上报一次播放器卡死。
 * @param what 用于日志说明超时操作的文本。
 * @return 无返回值。
 */
static void play_ack_timeout_bump(const char *what)
{

    int n = ++s_play.hang.no_ack; /* 更新后的连续确认超时次数 */
    bool report = n >= CODEC_HANG_TIMEOUTS && !s_play.hang.reported; /* 本次是否首次达到上报阈值 */
    /* 条件：本次首次达到连续超时上报阈值。 */
    if (report)
    {
        s_play.hang.reported = true;
    }
    joyinside_log_warn(TAG, "%s (no-ack=%d)", what, n);
    /* 条件：本次首次达到连续超时上报阈值。 */
    if (report)
    {
        joyinside_log_err(
            TAG,
            "US673 play engine unresponsive: %d consecutive play-acks lost, presumed hung",
            CODEC_HANG_TIMEOUTS);
    }
}

/**
 * @brief 在播放空闲且回复数据结束时解除半双工上行阻塞。
 * @return 无返回值。
 */
static void cloud_try_release_uplink(void)
{

    /* 条件一：播放器空闲；条件二：TTS 或书流已结束；条件三：上行仍被阻塞。 */
    if (s_play.state == PLAY_IDLE && (s_play.stream.tts_done || us673_book_eof()) &&
        s_play.stream.hd_block)
    {
        s_play.stream.hd_block = false;
        joyinside_log_info(TAG, "Uplink block cleared: reply done and playback idle");
    }
}

/**
 * @brief 起播跟踪窗口内累计取数链事件，窗口到点后只打一条汇总。
 *
 * 用于定位"起播后取数链在哪一环断"：GET 只计数不打日志，窗口结束用 get/out/fail 三个数
 * 区分"对端没再来取"与"我方收到 GET 但没发出去"。逐条打印会扰动时序、也可能淹没现场。
 * @param get 本次是否记录一次 0x020A 到达。
 * @param out_bytes 本次 0x020B 的字节数，0 表示本次没有数据帧事件。
 * @param out_ok 本次数据帧是否发送成功。
 * @return 无返回值。
 */
static void play_trace_tick(bool get, int out_bytes, bool out_ok)
{
    /* 条件：当前不在起播跟踪状态。 */
    if (s_play.trace.until_us == 0)
    {
        return;
    }
    /* 条件：跟踪窗口已到点，打汇总并结束跟踪。 */
    if (esp_timer_get_time() >= s_play.trace.until_us)
    {
        joyinside_log_info(TAG, "Audiobook start stats: get=%d out=%d fail=%d ring=%d started=%d",
                           s_play.trace.get, s_play.trace.out, s_play.trace.fail,
                           s_play.ring.used, s_play.started);
        s_play.trace.until_us = 0;
        return;
    }
    /* 条件：本次是一次 GET 到达，仅计数。 */
    if (get)
    {
        s_play.trace.get++;
    }
    /* 条件：本次有一帧 0x020B 的发送结果，按成败分别计数。 */
    if (out_bytes > 0)
    {
        /* 条件：数据帧成功进入 CIAS TX 队列。 */
        if (out_ok)
        {
            s_play.trace.out++;
        }
        /* 否则：数据帧发送失败，GET 仍待重试。 */
        else
        {
            s_play.trace.fail++;
        }
    }
}

/* 打印本轮播放的收发与丢弃字节数。 */
static void play_log_stat(void)
{
    joyinside_log_info(TAG,
                       "Play stats: in=%d out=%d drops=%d",
                       s_play.stat.in,
                       s_play.stat.out,
                       s_play.stat.drops);
}

/* 打印卡死轮次的两段超时上限，微秒换算成秒。 */
static void play_log_stuck_round(void)
{
    joyinside_log_err(TAG,
                      "Cloud round stuck (no data served for %ds / no 0x020d for %ds), "
                      "forcing round reset",
                      CLOUD_ROUND_IDLE_WDT_US / 1000000,
                      CLOUD_DRAIN_WDT_US / 1000000);
}

/* ── 4 定时器回调 ───────────────────────────────────────────────────────────── */

/**
 * @brief 定时器回调只投递 GET，实际状态处理仍由播放任务执行。
 * @param arg 定时器回调上下文，本函数不使用。
 * @return 无返回值。
 */
static void prebuf_timer_cb(void *arg)
{

    (void)arg;
    engine_post(PM_GET, 0, 0, NULL, 0);
}

/**
 * @brief 结束等待看门狗到期时只投递控制消息，由播放任务处理这次超时。
 * @param arg 定时器回调上下文，本函数不使用。
 * @return 无返回值。
 */
static void drain_wdt_cb(void *arg)
{

    (void)arg;
    engine_post(PM_CTRL, PC_DRAIN_TIMEOUT, 0, NULL, 0);
}

/* ── 5 取数与送数步骤 ─────────────────────────────────────────────────────────── */

/**
 * @brief 请求 US673 启动本轮播放并初始化本轮播放状态。
 *
 * 只在"已有数据可供拉取"时发送：对端收到启动命令会立即持续 GET，早发只会让它空转等数据，
 * 长时间空转会把它自己的取数重发状态搞坏（实测 1.8s 空转后解码器起播即断粮并异常复位）。
 * @return 无返回值。
 */
static void play_start_locked(void)
{
    /* 条件：播放启动命令未能进入 CIAS TX 队列。 */
    if (!cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL, NULL))
    {
        return;
    }
    s_play.started = true;
    s_play.round_gen = s_play.owner_gen;
    s_play.stat.in = s_play.stat.out = s_play.stat.drops = 0;
    us673_book_on_stream_started();
    /* 条件：本轮为有声书；开启取数链跟踪窗口，用于定位起播后链路中断的方向。 */
    if (drv_us673_is_book())
    {
        s_play.trace.until_us = esp_timer_get_time() + PLAY_START_TRACE_US;
        s_play.trace.get = 0;
        s_play.trace.out = 0;
        s_play.trace.fail = 0;
    }
    /* 条件：本轮为云对话回复而非书流；书流由自身预缓冲和欠载机制管理，不启动本轮看门狗。 */
    if (!drv_us673_is_book())
    {
        /* 回复首次起播就启动看门狗：对端此后始终不取数、没有数据送出时也能靠它自愈结束本轮。 */
        drain_wdt_arm_locked(CLOUD_ROUND_IDLE_WDT_US);
    }
}

/* 本轮还没起播时补发启动命令；书流必须先攒够预缓冲。 */
static void play_start_if_ready(void)
{
    /* 前置条件：已起播、当前不是云播放来源，或提示音正占用通道。 */
    if (s_play.started || s_play.state != PLAY_CLOUD || us673_prompt_active())
    {
        return;
    }
    /* 前置条件：当前是有声书且数据还不到预缓冲目标；章节短于目标时由 EOF 结束等待。 */
    if (drv_us673_is_book() && us673_book_prebuffer_hold(s_play.ring.used))
    {
        return;
    }
    play_start_locked();
}

/* 声学测试：取环里的 PCM，环空且数据已写完时才发结束帧。 */
static void play_pick_test_frame(stream_frame_t *frame)
{
    frame->len = play_ring_peek(s_play.send_scratch, CIAS_MAX_DATA_LEN);
    /* 条件一：播放环已空；条件二：测试数据已全部入队；条件三：结束帧还没发过。 */
    if (frame->len == 0 && s_play.stream.tts_done && !s_play.stream.end_sent)
    {
        frame->send_end = true;
    }
}

/* 云端回复或书流：先满足预缓冲，再决定发数据、发结束帧或登记欠载。 */
static bool play_pick_cloud_frame(stream_frame_t *frame)
{
    /* 前置条件：书流还没攒够预缓冲，本轮先不发数据。 */
    if (drv_us673_is_book() && us673_book_prebuffer_hold(s_play.ring.used))
    {
        return false;
    }
    frame->len = play_ring_peek(s_play.send_scratch, CIAS_MAX_DATA_LEN);
    /* 条件一：播放环已空；条件二：还没发过结束帧；条件三：书流已到 EOF 或普通 TTS 已写完。 */
    if (frame->len == 0 && !s_play.stream.end_sent &&
        (drv_us673_is_book() ? us673_book_eof() : s_play.stream.tts_done))
    {
        frame->send_end = true;
        return true;
    }
    /* 条件：环已空但本轮还没结束，登记书流欠载。 */
    if (frame->len == 0)
    {
        us673_book_on_empty();
    }
    return true;
}

/* 按当前播放来源选出本轮要发的一帧；返回 false 表示书流还在预缓冲，本轮不响应。 */
static bool play_pick_frame(stream_frame_t *frame)
{
    frame->len = 0;
    frame->send_end = false;

    /* 条件：当前播放来源是声学测试。 */
    if (s_play.state == PLAY_TEST)
    {
        play_pick_test_frame(frame);
        return true;
    }
    /* 条件：当前播放来源既不是声学测试也不是云端播放，本轮没有帧可发。 */
    if (s_play.state != PLAY_CLOUD)
    {
        return true;
    }
    return play_pick_cloud_frame(frame);
}

/* 发送一帧播放数据；成功后才推进播放环游标和统计。 */
static bool play_send_data_frame(int len)
{
    /* 条件：数据帧没能进入 CIAS TX 队列，GET 保留待定时器重试。 */
    if (!cias_send(BYLE_CODEC_PLAY_DATA_RECV, MP3_FILL, len, s_play.send_scratch, NULL))
    {
        play_trace_tick(false, len, false);
        return false;
    }
    play_ring_drop(len);
    s_play.stat.out += len;
    play_trace_tick(false, len, true);
    /* 条件：发的是云端或书流数据，需要推进书流发送统计。 */
    if (s_play.state == PLAY_CLOUD)
    {
        us673_book_on_data_sent();
    }
    s_play.stream.parked_get = false;
    return true;
}

/* 发送本轮唯一的播放结束帧，并启动结束等待看门狗。 */
static bool play_send_end_frame(void)
{
    /* 条件：结束帧没能进入 CIAS TX 队列。 */
    if (!cias_send(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL, NULL))
    {
        return false;
    }
    /* 条件一：云播放正在结束；条件二：声学测试播放正在结束。 */
    if (s_play.state == PLAY_CLOUD || s_play.state == PLAY_TEST)
    {
        s_play.stream.end_sent = true;
        drain_wdt_arm_locked(CLOUD_DRAIN_WDT_US);
    }
    s_play.stream.parked_get = false;
    return true;
}

/* 把选出的帧发出去；没发成功时安排一次重试。 */
static bool play_serve_stream_frame(void)
{
    stream_frame_t frame = { 0 };
    /* 前置条件：书流还在预缓冲，本轮不响应 GET。 */
    if (!play_pick_frame(&frame))
    {
        return false;
    }

    bool served = frame.len > 0 && play_send_data_frame(frame.len);
    /* 条件：本轮选出的是结束帧。 */
    if (frame.send_end && play_send_end_frame())
    {
        served = true;
    }
    /* 条件一：本次没发成功；条件二：GET 还等着；条件三：确实有帧要重发。 */
    if (!served && s_play.stream.parked_get && (frame.len > 0 || frame.send_end))
    {
        play_retry_arm_locked();
    }
    return served;
}

/* 产测回环：把播放环里的数据原样送回对端。 */
static bool play_serve_factory_loopback(void)
{
    int n = play_ring_peek(s_play.send_scratch, CIAS_MAX_DATA_LEN);
    /* 条件一：回环数据非空；条件二：数据帧成功进入 CIAS TX 队列。 */
    if (n > 0 && cias_send(BYLE_CODEC_PLAY_DATA_RECV, MP3_FILL, n, s_play.send_scratch, NULL))
    {
        play_ring_drop(n);
        s_play.stream.parked_get = false;
        return true;
    }
    return false;
}

/* 产测音调模式：现场生成一块产测 PCM 送出。 */
static bool play_serve_factory_tone(void)
{
    int n = factory_audio_fill_pcm(s_play.send_scratch, CIAS_MAX_DATA_LEN);
    /* 条件：产测 PCM 数据帧成功进入 CIAS TX 队列。 */
    if (!cias_send(BYLE_CODEC_PLAY_DATA_RECV, MP3_FILL, n, s_play.send_scratch, NULL))
    {
        return false;
    }
    s_play.stream.parked_get = false;
    return true;
}

/**
 * @brief 响应 US673 的 0x020A GET 请求。
 *
 * 优先级依次为产测回环、产测音调、提示音、声学测试、云端或书流。只有 CIAS 帧成功
 * 入 TX 队列后才移动播放环读指针；发送失败保留 parked_get，并通过定时器重试。
 * @return true 表示已发送数据或结束帧，false 表示本次没有完成响应。
 */
static bool play_serve_get_locked(void)
{
    /* 第 1 步：本轮还没起播时先补发启动命令。 */
    play_start_if_ready();

    /* 第 2 步：没有待处理 GET 时不产生任何下行帧。 */
    if (!s_play.stream.parked_get)
    {
        return false;
    }

    /* 第 3 步：产测回环优先占用下行通道。 */
    if (factory_audio_loopback())
    {
        return play_serve_factory_loopback();
    }

    /* 第 4 步：产测音调模式其次。 */
    if (factory_audio_active())
    {
        return play_serve_factory_tone();
    }

    /* 第 5 步：提示音自己管分块和结束帧。 */
    if (us673_prompt_active())
    {
        return us673_prompt_on_get();
    }

    /* 第 6 步：云流和书流先满足预缓冲，再发数据、发结束帧或登记欠载。 */
    return play_serve_stream_frame();
}

/**
 * @brief 记录一项待响应的 GET，并立即尝试按当前播放源供数。
 * @return true 表示本次 GET 已送出播放数据或结束帧，false 表示本次没有完成响应。
 */
static bool play_on_get_locked(void)
{

    s_play.stream.parked_get = true;
    /* 条件一：共享播放器空闲；条件二：产测音频未占用播放通道。 */
    if (s_play.state == PLAY_IDLE && !factory_audio_active())
    {
        joyinside_log_warn(TAG, "RX GET landed in IDLE (parked, not dropped)");
    }
    return play_serve_get_locked();
}

/* 提示音占用通道期间：先缓存数据，等提示音结束后再续播。 */
static void play_cache_during_prompt(const uint8_t *data, int len, bool require_book)
{
    s_play.round_gen = s_play.owner_gen;
    play_ring_write(data, len);
    s_play.stat.in += len;
    /* 条件：提示音期间到达的是普通云流而不是书流数据。 */
    if (!require_book)
    {
        us673_prompt_mark_follow_feed();
    }
}

/* 进入云播放来源；旧轮次已发过结束帧时重新打开数据流。 */
static void play_enter_cloud_stream(void)
{
    s_play.state = PLAY_CLOUD;
    /* 条件：旧播放轮次已经发送过结束帧。 */
    if (s_play.stream.end_sent)
    {
        s_play.stream.end_sent = false;
        s_play.stream.tts_done = false;
        us673_book_on_stream_reopened();
        drain_wdt_disarm();
    }
}

/* 书流首包交给 MP3 对齐逻辑，其余数据直接追加到播放环。 */
static void play_write_stream_data(const uint8_t *data, int len, bool require_book)
{
    /* 条件一：数据来自有声书；条件二：书流首包仍待 MP3 对齐。 */
    if (require_book && us673_book_lead_pending())
    {
        s_play.stat.in += us673_book_write_lead(data, len);
        return;
    }
    play_ring_write(data, len);
    s_play.stat.in += len;
}

/**
 * @brief 在播放任务上下文接收一块云流或书流数据，并推进起播与供数状态。
 * @param data 待写入的云流或书流数据地址。
 * @param len 待写入的数据字节数。
 * @param require_book 是否要求当前播放源为有声书。
 * @return 无返回值。
 */
static void play_data_write(const uint8_t *data, int len, bool require_book)
{
    /* 前置条件：播放环不可用、长度越界、OTA 期间或书流所有权不符时直接丢弃。 */
    if (!is_play_data_acceptable(len, require_book))
    {
        return;
    }

    /* 提示音占用通道期间只缓存数据，不碰播放状态。 */
    if (us673_prompt_active())
    {
        play_cache_during_prompt(data, len, require_book);
        return;
    }

    /* 进入云播放来源，再把这一块数据写进播放环。 */
    play_enter_cloud_stream();
    play_write_stream_data(data, len, require_book);

    /* 喂数据也是起播跟踪窗口的心跳：GET 停了仍能把窗口汇总打出来。 */
    play_trace_tick(false, 0, false);
    play_serve_get_locked();
}

/**
 * @brief 从服务任务同步调用播放任务。
 * @param ctrl 声学测试播放控制码。
 * @param timeout_ms 等待控制完成的最长毫秒数。
 * @return ESP_OK 表示控制成功，其余值表示未就绪、投递失败或等待超时。
 */
static esp_err_t test_play_control(uint16_t ctrl, uint32_t timeout_ms)
{
    /* 条件一：播放队列未创建；条件二：完成信号量未创建；条件三：控制锁未创建。 */
    if (!s_play.msg_queue || !s_test_play.done || !s_test_play.control_lock)
    {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_test_play.control_lock, portMAX_DELAY);
    uint32_t request = ++s_test_play.request; /* 本次同步控制请求序号 */
    s_test_play.result = ESP_FAIL;
    esp_err_t result = ESP_OK; /* 返回给调用方的控制结果 */
    /* 条件：控制消息未能在限定时间内进入播放队列。 */
    if (!engine_post_wait(PM_CTRL, ctrl, request, NULL, 0, pdMS_TO_TICKS(PLAY_CTRL_POST_WAIT_MS)))
    {
        result = ESP_FAIL;
        goto done;
    }
    TickType_t start = xTaskGetTickCount();         /* 本次等待的起始时刻 */
    TickType_t timeout = pdMS_TO_TICKS(timeout_ms); /* 控制完成等待时长 */
    while (s_test_play.ack != request)
    {
        TickType_t elapsed = xTaskGetTickCount() - start; /* 已等待的系统节拍数 */
        /* 条件一：已达到等待期限；条件二：剩余期限内未收到完成信号。 */
        if (elapsed >= timeout || xSemaphoreTake(s_test_play.done, timeout - elapsed) != pdTRUE)
        {
            result = ESP_ERR_TIMEOUT;
            goto done;
        }
    }
    result = s_test_play.result;

done:
    xSemaphoreGive(s_test_play.control_lock);
    return result;
}

/* 结束本轮云播放：补发结束帧、放开上行阻塞并通知书流模块。 */
static void play_end_cloud_round(void)
{
    /* 条件：本轮还没发过结束帧。 */
    if (!s_play.stream.end_sent)
    {
        (void)cias_send(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL, NULL);
    }
    s_play.state = PLAY_IDLE;
    cloud_try_release_uplink();
    s_play.stream.tts_done = false;
    us673_book_on_play_end();
    s_play.stream.end_sent = false;
    s_play.stream.parked_get = false;
}

/* 把卡死的云播放轮次清回空闲。 */
static void play_drop_stuck_cloud_round(void)
{
    play_ring_reset();
    s_play.state = PLAY_IDLE;
    s_play.started = false;
    s_play.stream.tts_done = false;
    s_play.stream.end_sent = false;
    s_play.stream.parked_get = false;
    s_play.stream.hd_block = false;
    s_play.hang.no_ack = 0;
    s_play.hang.reported = false;
}

/* 起播声学测试前清空上一轮播放状态。 */
static void play_reset_before_test_start(void)
{
    us673_prompt_cancel_all();
    s_play.owner_gen++;
    play_stream_reset();
}

/* 发送 PCM 解码类型和播放启动命令，返回两者是否都已进入 CIAS TX 队列。 */
static bool test_play_send_pcm_start(void)
{
    /* PCM 解码配置：前 4 字节解码类型，接着 4 字节采样率，其余补零。 */
    uint8_t cfg[PLAY_DEC_CFG_LEN] = { 0 };
    uint32_t type = CIAS_DEC_TYPE_PCM;
    uint32_t rate = PLAY_TEST_PCM_RATE_HZ;
    memcpy(cfg, &type, sizeof(type));
    memcpy(cfg + 4, &rate, sizeof(rate));

    /* CIAS 控制帧发送选项 */
    cias_send_options_t options =
    {
        .wait_ticks = pdMS_TO_TICKS(PLAY_CTRL_CIAS_WAIT_MS),
    };
    /* 已确认播放器空闲，不再发送会产生无代次结束确认的 INTERRUPT。 */
    return cias_send(BYLE_CODEC_SET_DEC_TYPE, DEF_FILL, sizeof(cfg), cfg, &options) &&
           cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL, &options);
}

/* 确保 US673 那边有一帧播放中断：已有结束确认在途时直接复用。 */
static bool test_play_stop_interrupt(void)
{
    /* 条件：本轮结束帧已发出，对端会自己结束当前播放。 */
    if (s_play.stream.end_sent)
    {
        return true;
    }
    /* CIAS 控制帧发送选项 */
    cias_send_options_t options =
    {
        .wait_ticks = pdMS_TO_TICKS(PLAY_CTRL_CIAS_WAIT_MS),
    };
    return cias_send(BYLE_CODEC_INTERRUPT_TTS_PLAY, DEF_FILL, 0, NULL, &options);
}

/* 发一帧恢复 MP3 解码类型的配置。 */
static bool test_play_send_mp3_config(void)
{
    uint32_t type = CIAS_DEC_TYPE_MP3;
    /* CIAS 控制帧发送选项 */
    cias_send_options_t options =
    {
        .wait_ticks = pdMS_TO_TICKS(PLAY_CTRL_CIAS_WAIT_MS),
    };
    return cias_send(BYLE_CODEC_SET_DEC_TYPE, DEF_FILL, sizeof(type), (uint8_t *)&type, &options);
}

/* 读一次当前播放来源，供结束确认分支使用。 */
static tts_end_target_t tts_end_take_target(void)
{
    tts_end_target_t target = { 0 };

    target.cloud_done = s_play.state == PLAY_CLOUD;
    target.test_stopping = s_play.state == PLAY_TEST_STOPPING;
    target.test_done = s_test_play.active || target.test_stopping;
    target.stop_request = target.test_stopping ? s_test_play.stop_request : 0;
    return target;
}

/* 一次播放结束确认之后，把共享播放状态清回空闲。 */
static void play_clear_after_tts_end(void)
{
    s_play.hang.no_ack = 0;
    s_play.hang.reported = false;
    drain_wdt_disarm();
    s_play.started = false;
    play_ring_reset();
    s_play.state = PLAY_IDLE;
    s_play.stream.tts_done = false;
    s_play.stream.end_sent = false;
    s_play.stream.parked_get = false;
    s_play.stream.hd_block = false;
}

/* 声学测试的停止确认在这里回执，避免确认串进下一轮。 */
static void play_finish_test_stop(const tts_end_target_t *target)
{
    /* 条件：本次确认结束了声学测试播放。 */
    if (target->test_done)
    {
        s_test_play.active = false;
    }
    /* 条件：本次确认对应显式停止请求，其它情况不需要回执。 */
    if (!target->test_stopping)
    {
        return;
    }
    s_test_play.stop_request = 0;
    s_test_play.ack = target->stop_request;
    xSemaphoreGive(s_test_play.done);
}

/* 有声书结束后自动进入追问，不再等唤醒词。 */
static void play_open_followup_mic(void)
{
    (void)cias_send(BYLE_CODEC_SET_ENTER_WAKE_UP, DEF_FILL, 0, NULL, NULL);
    joyinside_log_info(TAG, "Post-book follow-up: mic opened without wake word");
}

/* ── 6 事件处理 ────────────────────────────────────────────────────────────── */

/**
 * @brief 在播放任务上下文登记并服务一个 GET 事件，并按需刷新回复轮次无进展看门狗。
 * @return 无返回值。
 */
static void engine_on_get(void)
{
    play_trace_tick(true, 0, false);
    bool served = play_on_get_locked(); /* 本次 GET 是否已送出播放数据或结束帧 */

    /* 条件一：本次 GET 确实送出了帧，说明回复轮次仍在推进；
       条件二：当前仍为云对话回复轮次；
       条件三：轮次尚未发送结束帧，结束帧之后等确认的时限由结束等待看门狗单独计时；
       条件四：本次不是书流轮次，书流由自身预缓冲和欠载机制管理。
       只有真正送出数据的 GET 才算进展，连续无数据送出达到时限即判定对端不再取数或数据源中断，
       由看门狗复位本轮并回调 on_reply_finished 通知上层。 */
    if (served && s_play.state == PLAY_CLOUD && !s_play.stream.end_sent && !drv_us673_is_book())
    {
        drain_wdt_arm_locked(CLOUD_ROUND_IDLE_WDT_US);
    }
}

/**
 * @brief 处理无代次的 0x020D 播放结束确认。
 *
 * 提示音优先消费确认；声学测试停止时完成同步停止；普通云播放通知上层结束回调。
 * @return 无返回值。
 */
static void engine_on_tts_end(void)
{
    /* 前置条件：这次确认已被提示音状态机用掉。 */
    if (us673_prompt_on_tts_end())
    {
        return;
    }

    /* 先记下这次确认属于哪个播放来源，再把共享播放状态清回空闲。 */
    tts_end_target_t target = tts_end_take_target();
    play_clear_after_tts_end();
    play_finish_test_stop(&target);

    /* 条件：有声书结束后需要免唤醒直接进入追问。 */
    if (us673_book_on_tts_end(target.cloud_done && !target.test_done))
    {
        play_open_followup_mic();
    }

    /* 条件一：本次结束的是云播放；条件二：不是测试播放；条件三：已注册回复结束回调。 */
    if (target.cloud_done && !target.test_done && s_cb.on_reply_finished)
    {
        s_cb.on_reply_finished(s_cb.ctx);
    }
}

/**
 * @brief 按来源标志分派播放数据。
 * @param feed_flags 数据来源标志。
 * @param data 待处理的音频数据地址。
 * @param len 音频数据字节数。
 * @return 无返回值。
 */
static void engine_feed(uint16_t feed_flags, const uint8_t *data, int len)
{
    /* 条件：数据来自产测回环。 */
    if ((feed_flags & PLAY_FEED_FACTORY) != 0)
    {
        /* 条件：产测音频处于回环模式。 */
        if (factory_audio_loopback())
        {
            play_ring_write(data, len);
            play_serve_get_locked();
        }
        return;
    }
    /* 条件：数据来自声学测试 PCM。 */
    if ((feed_flags & PLAY_FEED_TEST) != 0)
    {
        /* 条件一：声学测试播放已激活；条件二：播放器仍由声学测试持有。 */
        if (s_test_play.active && s_play.state == PLAY_TEST)
        {
            play_ring_write(data, len);
            s_play.stat.in += len;
            play_serve_get_locked();
        }
        return;
    }
    play_data_write(data, len, (feed_flags & PLAY_FEED_BOOK) != 0);
}

/* PC_SET_BOOK：进入或退出有声书数据源。 */
static void ctrl_set_book(uint32_t arg)
{
    us673_book_ctrl_set(arg != 0);
}

/* PC_RESET_OWNER：递增所有权代次，清掉旧轮次的播放状态。 */
static void ctrl_reset_owner(void)
{
    us673_prompt_cancel_all();
    s_play.owner_gen++;
    s_play.state = PLAY_IDLE;
    s_play.started = false;
    play_ring_reset();
    drain_wdt_disarm();
    prebuf_timer_disarm_locked();
    us673_book_on_owner_reset();
    us673_clear_wake_pending();
}

/* PC_PLAY_END：结束当前云播放轮次，必要时补发结束帧。 */
static void ctrl_play_end(void)
{
    drain_wdt_disarm();
    prebuf_timer_disarm_locked();

    /* 提示音仍占用播放器时只清启动标记，不动它的数据。 */
    if (us673_prompt_active())
    {
        s_play.started = false;
        return;
    }

    play_log_stat();
    s_play.started = false;

    /* 条件：当前结束的是云端 TTS 或有声书播放。 */
    if (s_play.state == PLAY_CLOUD)
    {
        play_end_cloud_round();
    }
}

/* PC_PLAY_RESET：只清仍属于当前所有者的播放缓冲。 */
static void ctrl_play_reset(void)
{
    /* 条件一：当前为云播放；条件二：播放轮次仍属于当前所有者。 */
    if (s_play.state == PLAY_CLOUD && s_play.round_gen == s_play.owner_gen)
    {
        play_ring_reset();
        return;
    }
    /* 条件：播放轮次代次已落后于当前所有者，忽略过期轮次的复位请求。 */
    if (s_play.round_gen != s_play.owner_gen)
    {
        joyinside_log_warn(TAG,
                           "play_reset ignored: stale round (play=%d round_gen=%u owner_gen=%u)",
                           (int)s_play.state,
                           (unsigned)s_play.round_gen,
                           (unsigned)s_play.owner_gen);
    }
}

/* PC_FORCE_END：同步强制结束当前有声书轮次。 */
static void ctrl_force_end(uint32_t sync_id)
{
    us673_book_ctrl_complete(sync_id, us673_book_ctrl_force_end());
}

/* PC_ARM_FOLLOWUP：记下有声书结束后要免唤醒直接进入追问。 */
static void ctrl_arm_followup(void)
{
    us673_book_ctrl_arm_followup();
}

/* PC_CLEAR_FOLLOWUP：取消有声书结束后的自动进入追问。 */
static void ctrl_clear_followup(void)
{
    us673_book_ctrl_clear_followup();
}

/* PC_UPLINK_BEGIN：进入半双工回复阶段，禁止普通麦克风上行。 */
static void ctrl_uplink_begin(void)
{
    s_play.stream.hd_block = true;
    s_play.stream.tts_done = false;
    us673_book_on_uplink_begin();
    s_play.stream.end_sent = false;
    s_play.stream.parked_get = false;
    drain_wdt_disarm();
}

/* PC_UPLINK_CLEAR：结束半双工回复阶段，允许普通麦克风上行。 */
static void ctrl_uplink_clear(void)
{
    s_play.stream.hd_block = false;
    s_play.stream.tts_done = false;
    us673_book_on_uplink_clear();
    s_play.stream.end_sent = false;
    s_play.stream.parked_get = false;
    us673_prompt_clear_continuation();
    drain_wdt_disarm();
}

/* PC_REPLY_ALL_SENT：普通 TTS 已全部入队，试着把剩下的数据发完。 */
static void ctrl_reply_all_sent(void)
{
    s_play.stream.tts_done = true;
    play_serve_get_locked();
    cloud_try_release_uplink();
}

/* PC_BOOK_ALL_SENT：有声书章节数据已全部入队。 */
static void ctrl_book_all_sent(void)
{
    us673_book_ctrl_all_sent();
}

/* PC_SET_PREBUF：更新有声书起播预缓冲门限。 */
static void ctrl_set_prebuf(uint32_t arg)
{
    us673_book_ctrl_set_prebuffer(arg);
}

/* PC_RECOVER：为指定所有权代次重建书流播放轮次。 */
static void ctrl_recover(uint32_t arg, uint32_t sync_id)
{
    us673_book_ctrl_complete(sync_id, us673_book_ctrl_recover(arg));
}

/* PC_DRAIN_TIMEOUT：结束等待看门狗到期，复位真正卡死的云播放轮次。 */
static void ctrl_drain_timeout(void)
{
    /* 前置条件：云播放轮次仍在，且这次到期的确是最近一次启动的看门狗。 */
    if (!is_drain_wdt_expired_for_cloud())
    {
        return;
    }

    us673_book_on_drain_timeout();
    play_drop_stuck_cloud_round();
    play_log_stuck_round();

    /* 条件：已注册回复播放完成回调。 */
    if (s_cb.on_reply_finished)
    {
        s_cb.on_reply_finished(s_cb.ctx);
    }
}

/* PC_OTA_BEGIN：进入 OTA 静默，清空全部播放来源。 */
static void ctrl_ota_begin(void)
{
    us673_prompt_cancel_all();
    s_play.owner_gen++;
    s_play.state = PLAY_IDLE;
    s_play.started = false;
    factory_audio_force_off();
    play_ring_reset();
    drain_wdt_disarm();
    prebuf_timer_disarm_locked();
    s_play.stream.tts_done = false;
    s_play.stream.end_sent = false;
    s_play.stream.parked_get = false;
    s_play.stream.hd_block = false;
    us673_book_on_ota_begin();
}

/* PC_FACTORY_APPLY：在播放任务里切换产测音频模式。 */
static void ctrl_factory_apply(uint32_t arg, uint32_t sync_id)
{
    us673_factory_apply((int)arg);
    us673_factory_ctrl_complete(sync_id, true);
}

/* PC_TEST_PCM_START：把 US673 切到 PCM 解码并启动声学测试播放。 */
static void ctrl_test_pcm_start(uint32_t request)
{
    /* 前置条件：产测音频、提示音或别的音源仍占用播放器时直接回失败。 */
    if (factory_audio_active() || us673_prompt_active() || s_play.state != PLAY_IDLE)
    {
        test_play_ack(request, ESP_ERR_INVALID_STATE);
        return;
    }

    play_reset_before_test_start();
    bool ok = test_play_send_pcm_start();
    /* 条件：解码类型和启动命令都已进入 CIAS TX 队列。 */
    if (ok)
    {
        s_play.state = PLAY_TEST;
        s_play.started = true;
        s_play.round_gen = s_play.owner_gen;
    }
    s_test_play.active = ok;
    s_test_play.stop_request = 0;
    test_play_ack(request, ok ? ESP_OK : ESP_FAIL);
}

/* PC_TEST_PCM_FINISH：测试数据已全部入队，等环空后发唯一的结束帧。 */
static void ctrl_test_pcm_finish(void)
{
    /* 条件：声学测试播放仍在进行。 */
    if (s_test_play.active)
    {
        s_play.stream.tts_done = true;
        play_serve_get_locked();
    }
}

/* PC_TEST_PCM_STOP：中断声学测试播放，恢复 MP3 解码。 */
static void ctrl_test_pcm_stop(uint32_t request)
{
    bool interrupt_queued = test_play_stop_interrupt();
    /* 条件：中断命令已入队，MP3 解码配置才跟着发。 */
    bool configured = interrupt_queued && test_play_send_mp3_config();

    play_ring_reset();
    drain_wdt_disarm();
    prebuf_timer_disarm_locked();
    s_play.started = false;
    s_play.stream.tts_done = false;
    s_play.stream.end_sent = false;
    s_play.stream.parked_get = false;
    s_test_play.result = configured ? ESP_OK : ESP_FAIL;

    /* 条件：已有结束确认在途或本次中断命令已入队，等 0x020D 到达再完成停止。 */
    if (interrupt_queued)
    {
        s_play.state = PLAY_TEST_STOPPING;
        s_test_play.stop_request = request;
        return;
    }

    /* 否则：没有结束确认可等，立即回失败，避免同步调用者白等。 */
    s_play.state = PLAY_IDLE;
    s_test_play.active = false;
    s_test_play.stop_request = 0;
    s_test_play.ack = request;
    xSemaphoreGive(s_test_play.done);
}

/* PC_TEST_LOCAL_RESET：US673 即将硬复位，只清本地状态，不发协议帧。 */
static void ctrl_test_local_reset(uint32_t request)
{
    play_stream_reset();
    s_test_play.active = false;
    s_test_play.stop_request = 0;
    test_play_ack(request, ESP_OK);
}

/* OTA 期间拒绝一项播放控制，并给同步等待者回一个失败结果。 */
static void engine_reject_ctrl_during_ota(uint16_t ctrl, uint32_t arg, uint32_t sync_id)
{
    /* 声学测试的同步控制用自己的完成信号量回执，不能落进书流的完成通道。 */
    if (is_test_play_ctrl(ctrl))
    {
        /* 测试结束标记没有同步等待者，不用回执。 */
        if (ctrl != PC_TEST_PCM_FINISH)
        {
            test_play_ack(arg, ESP_ERR_INVALID_STATE);
        }
        return;
    }

    /* 有声书控制先回失败；产测模式切换再补一份自己的回执。 */
    us673_book_ctrl_complete(sync_id, false);
    /* 条件：被拒绝的是产测模式切换控制。 */
    if (ctrl == PC_FACTORY_APPLY)
    {
        us673_factory_ctrl_complete(sync_id, false);
    }
}

/**
 * @brief 串行执行一项播放控制，并把同步结果回执给对应模块。
 * @param ctrl 待执行的播放控制码。
 * @param arg 控制参数或声学测试同步请求序号。
 * @param sync_id 有声书或产测控制的同步请求序号。
 * @return 无返回值。
 */
static void engine_ctrl(uint16_t ctrl, uint32_t arg, uint32_t sync_id)
{
    /* 前置条件：OTA 期间除 OTA 启动之外的控制一律拒绝并回执失败。 */
    if (drv_us673_is_ota_running() && ctrl != PC_OTA_BEGIN)
    {
        engine_reject_ctrl_during_ota(ctrl, arg, sync_id);
        return;
    }

    /* 按控制码调用对应的处理函数，一个控制码只做一件事。 */
    switch (ctrl)
    {
    case PC_SET_BOOK:         ctrl_set_book(arg);               break;
    case PC_RESET_OWNER:      ctrl_reset_owner();               break;
    case PC_PLAY_END:         ctrl_play_end();                  break;
    case PC_PLAY_RESET:       ctrl_play_reset();                break;
    case PC_FORCE_END:        ctrl_force_end(sync_id);          break;
    case PC_ARM_FOLLOWUP:     ctrl_arm_followup();              break;
    case PC_CLEAR_FOLLOWUP:   ctrl_clear_followup();            break;
    case PC_UPLINK_BEGIN:     ctrl_uplink_begin();              break;
    case PC_UPLINK_CLEAR:     ctrl_uplink_clear();              break;
    case PC_REPLY_ALL_SENT:   ctrl_reply_all_sent();            break;
    case PC_BOOK_ALL_SENT:    ctrl_book_all_sent();             break;
    case PC_SET_PREBUF:       ctrl_set_prebuf(arg);             break;
    case PC_RECOVER:          ctrl_recover(arg, sync_id);       break;
    case PC_DRAIN_TIMEOUT:    ctrl_drain_timeout();             break;
    case PC_OTA_BEGIN:        ctrl_ota_begin();                 break;
    case PC_FACTORY_APPLY:    ctrl_factory_apply(arg, sync_id); break;
    case PC_TEST_PCM_START:   ctrl_test_pcm_start(arg);         break;
    case PC_TEST_PCM_FINISH:  ctrl_test_pcm_finish();           break;
    case PC_TEST_PCM_STOP:    ctrl_test_pcm_stop(arg);          break;
    case PC_TEST_LOCAL_RESET: ctrl_test_local_reset(arg);       break;
    default:
        break;
    }
}

/* ── 7 对外 API ──────────────────────────────────────────────────────────── */

/**
 * @brief 返回当前播放器所有权代次，供带代次保护的 CIAS 控制帧使用。
 * @return 当前播放器所有权代次。
 */
uint32_t play_owner_generation(void)
{
    return s_play.owner_gen;
}

/**
 * @brief 非阻塞投递普通云端 TTS 数据，非法长度或 OTA 期间直接丢弃。
 * @param data 待投递的云端 TTS 数据地址。
 * @param len 待投递的数据字节数。
 * @return 无返回值。
 */
void drv_us673_play_feed(const uint8_t *data, int len)
{

    /* 条件一：OTA 正在运行；条件二：长度非正；条件三：长度超过单条消息容量。 */
    if (drv_us673_is_ota_running() || len <= 0 || len > PLAY_DATA_MAX_LEN)
    {
        return;
    }
    engine_post(PM_FEED, 0, 0, data, (uint16_t)len);
}

/**
 * @brief 异步通知播放引擎结束当前云流。
 * @return 无返回值。
 */
void drv_us673_play_end(void)
{

    engine_post(PM_CTRL, PC_PLAY_END, 0, NULL, 0);
}

/**
 * @brief 异步请求清空当前所有者的播放缓冲。
 * @return 无返回值。
 */
void drv_us673_play_reset(void)
{

    engine_post(PM_CTRL, PC_PLAY_RESET, 0, NULL, 0);
}

/**
 * @brief 异步请求递增播放器所有权代次并淘汰旧轮次。
 * @return 无返回值。
 */
void drv_us673_reset_owner(void)
{

    engine_post(PM_CTRL, PC_RESET_OWNER, 0, NULL, 0);
}

/**
 * @brief 退出产测音频时清空播放器来源、启动标记、待处理 GET 和播放环。
 * @return 无返回值。
 */
void play_factory_reset(void)
{
    s_play.state = PLAY_IDLE;
    s_play.started = false;
    s_play.stream.parked_get = false;
    play_ring_reset();
}

/**
 * @brief 查询播放器是否处于活动状态或仍有待发送数据。
 * @return true 表示播放器活动或仍有待发数据，false 表示完全空闲。
 */
bool drv_us673_is_playing(void)
{

    return s_play.state != PLAY_IDLE || s_play.ring.used > 0;
}

/**
 * @brief 返回播放环内尚未发送给 US673 的字节数。
 * @return 播放环内尚未发送的字节数。
 */
int drv_us673_pending_bytes(void)
{

    return s_play.ring.used;
}

/**
 * @brief 异步进入半双工回复阶段，禁止普通麦克风上行。
 * @return 无返回值。
 */
void drv_us673_uplink_block_begin(void)
{

    engine_post(PM_CTRL, PC_UPLINK_BEGIN, 0, NULL, 0);
}

/**
 * @brief 标记普通 TTS 数据已全部入队，并尝试在播放结束后解除上行阻塞。
 * @return 无返回值。
 */
void drv_us673_reply_all_sent(void)
{

    engine_post(PM_CTRL, PC_REPLY_ALL_SENT, 0, NULL, 0);
}

/**
 * @brief 异步清除半双工上行阻塞及当前回复的流控制标志。
 * @return 无返回值。
 */
void drv_us673_uplink_block_clear(void)
{

    engine_post(PM_CTRL, PC_UPLINK_CLEAR, 0, NULL, 0);
}

/**
 * @brief 查询半双工回复阶段是否仍禁止普通麦克风上行。
 * @return true 表示禁止普通麦克风上行，false 表示允许上行。
 */
bool play_uplink_blocked(void)
{
    return s_play.stream.hd_block;
}

/**
 * @brief 通知播放引擎进入 OTA 静默并清空各播放来源。
 * @return 无返回值。
 */
void us673_play_ota_begin(void)
{
    engine_post(PM_CTRL, PC_OTA_BEGIN, 0, NULL, 0);
}

/**
 * @brief 将 CIAS 0x020A 取数事件转交播放任务；OTA 期间忽略。
 * @return 无返回值。
 */
void us673_play_on_get(void)
{
    /* 条件：OTA 正在独占设备，忽略取数事件。 */
    if (drv_us673_is_ota_running())
    {
        return;
    }
    /* 条件：播放队列已满，本次 GET 无法入队。GET 是取数链唯一的续拉心跳，丢一次链就永久中断
       且没有任何重试，必须留下日志，否则无法从现场日志判断链路是从哪一侧断的。 */
    if (!engine_post(PM_GET, 0, 0, NULL, 0))
    {
        joyinside_log_warn(TAG, "GET dropped: play queue full");
    }
}

/**
 * @brief 将 CIAS 0x020D 播放结束确认转交播放任务；OTA 期间忽略。
 * @return 无返回值。
 */
void us673_play_on_tts_end(void)
{
    /* 条件：OTA 正在独占设备，忽略播放结束确认。 */
    if (drv_us673_is_ota_running())
    {
        return;
    }
    engine_post(PM_TTS_END, 0, 0, NULL, 0);
}

/**
 * @brief 同步请求播放任务启动声学测试 PCM 播放。
 * @return ESP_OK 表示启动成功，其余值表示当前状态不允许或协议发送失败。
 */
esp_err_t drv_us673_test_play_start(void)
{
    return test_play_control(PC_TEST_PCM_START, PLAY_TEST_START_TIMEOUT_MS);
}

/**
 * @brief 将一块已校验的声学测试 PCM 投递到播放任务。
 * @param data 待复制的 PCM 数据地址。
 * @param len PCM 数据字节数。
 * @return true 表示成功入队，false 表示状态、参数或队列不可用。
 */
bool drv_us673_test_play_feed(const uint8_t *data, int len)
{
    /* 条件一：测试播放未激活；条件二：数据地址为空；条件三：长度非正；
     * 条件四：长度超过单条播放消息容量。 */
    if (!s_test_play.active || !data || len <= 0 || len > PLAY_DATA_MAX_LEN)
    {
        return false;
    }
    return engine_post_wait(PM_FEED, PLAY_FEED_TEST, 0, data, (uint16_t)len,
                            pdMS_TO_TICKS(PLAY_TEST_FEED_WAIT_MS));
}

/**
 * @brief 标记测试 PCM 已全部入队，并等待播放结束确认。
 * @param timeout_ms 等待播放结束确认的最长毫秒数。
 * @return ESP_OK 表示播放已结束，ESP_FAIL 表示状态或投递失败，ESP_ERR_TIMEOUT 表示等待超时。
 */
esp_err_t drv_us673_test_play_finish(uint32_t timeout_ms)
{
    /* 条件一：测试播放未激活；条件二：结束标记未能进入播放队列。 */
    if (!s_test_play.active || !engine_post(PM_CTRL, PC_TEST_PCM_FINISH, 0, NULL, 0))
    {
        return ESP_FAIL;
    }
    TickType_t start = xTaskGetTickCount(); /* 等待播放结束的起始时刻 */
    while (s_test_play.active && xTaskGetTickCount() - start < pdMS_TO_TICKS(timeout_ms))
    {
        vTaskDelay(pdMS_TO_TICKS(PLAY_TEST_DONE_POLL_MS));
    }
    return s_test_play.active ? ESP_ERR_TIMEOUT : ESP_OK;
}

/**
 * @brief 中断声学测试播放并同步恢复 MP3 解码。
 * @param timeout_ms 等待停止确认的最长毫秒数。
 * @return ESP_OK 表示停止成功，其余值表示投递、协议发送或等待失败。
 */
esp_err_t drv_us673_test_play_stop(uint32_t timeout_ms)
{
    return test_play_control(PC_TEST_PCM_STOP, timeout_ms);
}

/**
 * @brief 强制复位前同步清除本地声学测试播放状态，不发送协议帧。
 * @param timeout_ms 等待本地状态清理完成的最长毫秒数。
 * @return ESP_OK 表示清理成功，其余值表示未就绪、投递失败或等待超时。
 */
esp_err_t us673_play_test_force_idle(uint32_t timeout_ms)
{
    return test_play_control(PC_TEST_LOCAL_RESET, timeout_ms);
}

/**
 * @brief 将完整提示音请求复制进播放队列。
 * @param request 完整提示音请求地址。
 * @param len 提示音请求字节数。
 * @return true 表示请求已入队，false 表示队列不可用或已满。
 */
bool us673_play_prompt_enqueue(const uint8_t *request, uint16_t len)
{
    return engine_post(PM_PROMPT, 0, 0, request, len);
}

/**
 * @brief 校验提示音所有权，保存可恢复书流并切换播放器来源。
 * @param owner_gen 请求持有的播放器所有权代次。
 * @param took_book 提示音是否接手了有声书播放。
 * @param resume_book 输出是否需要恢复有声书。
 * @return true 表示所有权有效且准备完成，false 表示代次失效或输出参数为空。
 */
bool us673_play_prompt_prepare(uint32_t owner_gen, bool took_book, bool *resume_book)
{
    /* 条件一：请求代次与当前所有者不符；条件二：恢复标志输出地址为空。 */
    if (owner_gen != s_play.owner_gen || !resume_book)
    {
        return false;
    }
    *resume_book = us673_book_prompt_prepare(took_book);
    /* 条件：提示音接手前播放器处于云端或有声书播放状态。 */
    if (s_play.state == PLAY_CLOUD)
    {
        /* 条件：被接手的云播放不能恢复为原有书流。 */
        if (!*resume_book)
        {
            play_ring_reset();
        }
        s_play.started = false;
    }
    s_play.state = PLAY_PROMPT;
    return true;
}

/**
 * @brief 发送一块提示音数据；TX 队列拥塞时保留 GET 并安排重试。
 * @param data 待发送的提示音数据地址。
 * @param len 提示音数据字节数。
 * @return true 表示数据帧已入 TX 队列，false 表示发送失败并已安排重试。
 */
bool us673_play_prompt_send_chunk(const uint8_t *data, int len)
{
    /* 条件：提示音数据帧未能进入 CIAS TX 队列。 */
    if (!cias_send(BYLE_CODEC_PLAY_DATA_RECV, MP3_FILL, len, data, NULL))
    {
        play_retry_arm_locked();
        return false;
    }
    s_play.stream.parked_get = false;
    return true;
}

/**
 * @brief 发送提示音数据结束帧；TX 队列拥塞时安排重试。
 * @return true 表示结束帧已入 TX 队列，false 表示发送失败并已安排重试。
 */
bool us673_play_prompt_send_end(void)
{
    /* 条件：提示音结束帧未能进入 CIAS TX 队列。 */
    if (!cias_send(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL, NULL))
    {
        play_retry_arm_locked();
        return false;
    }
    s_play.stream.parked_get = false;
    return true;
}

/**
 * @brief 提示音收到播放完成确认后清除超时状态，并通知书流模块。
 * @return 无返回值。
 */
void us673_play_prompt_drained(void)
{
    s_play.hang.no_ack = 0;
    s_play.hang.reported = false;
    drain_wdt_disarm();
    us673_book_prompt_drained();
}

/**
 * @brief 提示音成功结束后优先恢复书流，否则续播已缓存云流或回到空闲。
 * @param resume_book 是否尝试恢复先前书流。
 * @param follow_feed 是否存在需要续播的云流数据。
 * @return 无返回值。
 */
void us673_play_prompt_complete(bool resume_book, bool follow_feed)
{
    /* 条件：先前书流已成功恢复，这次提示音结束后的处理到此为止。 */
    if (us673_book_prompt_restore(resume_book))
    {
        return;
    }
    /* 条件一：播放环仍有缓存数据；条件二：提示音期间记录了续播请求。 */
    if (s_play.ring.used > 0 && follow_feed)
    {
        s_play.state = PLAY_CLOUD;
        s_play.started = true;
        (void)cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL, NULL);
        return;
    }
    play_ring_reset();
    s_play.state = PLAY_IDLE;
    s_play.started = false;
    cloud_try_release_uplink();
}

/**
 * @brief 提示音失败后尝试恢复书流；无法恢复时按请求决定是否清空播放环。
 * @param resume_book 是否尝试恢复先前书流。
 * @param reset_ring 无法恢复时是否清空播放环。
 * @return 无返回值。
 */
void us673_play_prompt_failed(bool resume_book, bool reset_ring)
{
    /* 条件一：先前书流无法恢复；条件二：调用方要求清空共享播放环。 */
    if (!us673_book_prompt_restore(resume_book) && reset_ring)
    {
        play_ring_reset();
    }
}

/**
 * @brief 提示音握手超时后记录故障并把共享播放器恢复为空闲。
 * @param reason 超时原因文本，可为空。
 * @return 无返回值。
 */
void us673_play_prompt_timeout(const char *reason)
{
    /* 条件：调用方提供了可记录的超时原因。 */
    if (reason)
    {
        play_ack_timeout_bump(reason);
    }
    s_play.state = PLAY_IDLE;
    s_play.started = false;
    s_play.stream.parked_get = false;
}

/**
 * @brief 在有限等待时间内投递普通有声书控制。
 * @param ctrl 有声书播放控制码。
 * @param arg 控制参数。
 * @return true 表示控制已入队，false 表示投递失败。
 */
bool us673_play_book_post_ctrl(uint16_t ctrl, uint32_t arg)
{
    return engine_post_wait(PM_CTRL, ctrl, arg, NULL, 0, pdMS_TO_TICKS(PLAY_POST_WAIT_MS));
}

/**
 * @brief 投递带请求序号的有声书控制，供调用方同步等待对应结果。
 * @param ctrl 有声书播放控制码。
 * @param arg 控制参数。
 * @param sync_id 同步请求序号。
 * @return true 表示同步控制已入队，false 表示队列不可用或投递失败。
 */
bool us673_play_book_post_ctrl_sync(uint16_t ctrl, uint32_t arg, uint32_t sync_id)
{
    /* 条件：播放消息队列尚未创建。 */
    if (!s_play.msg_queue)
    {
        return false;
    }
    /* 待投递的播放消息 */
    play_msg_t msg =
    {
        .type = PM_CTRL,
        .ctrl = ctrl,
        .arg = arg,
        .sync_id = sync_id,
    };
    return xQueueSend(s_play.msg_queue, &msg, pdMS_TO_TICKS(PLAY_POST_WAIT_MS)) == pdTRUE;
}

/**
 * @brief 在有限等待时间内复制并投递一块有声书数据。
 * @param data 待复制的有声书数据地址。
 * @param len 有声书数据字节数。
 * @return true 表示数据已入队，false 表示投递失败。
 */
bool us673_play_book_post_feed(const uint8_t *data, uint16_t len)
{
    return engine_post_wait(PM_FEED, PLAY_FEED_BOOK, 0, data, len, pdMS_TO_TICKS(PLAY_POST_WAIT_MS));
}

/**
 * @brief 判断当前播放状态和轮次代次是否仍由有声书持有。
 * @return true 表示当前书流仍持有播放通道，false 表示未持有。
 */
bool us673_play_book_channel_owned(void)
{
    return s_play.state == PLAY_CLOUD && s_play.round_gen == s_play.owner_gen;
}

/**
 * @brief 返回有声书模块可观察的播放环有效字节数。
 * @return 播放环内可供书流观察的有效字节数。
 */
int us673_play_book_ring_used(void)
{
    return s_play.ring.used;
}

/**
 * @brief 由播放任务把有声书数据写入共享播放环。
 * @param data 待写入的书流数据地址。
 * @param len 书流数据字节数。
 * @return 无返回值。
 */
void us673_play_book_ring_write(const uint8_t *data, int len)
{
    play_ring_write(data, len);
}

/**
 * @brief 由播放任务预览有声书环头数据而不消费。
 * @param buf 接收环头书流数据的缓冲区。
 * @param max_len 允许复制的最大字节数。
 * @return 实际复制的字节数。
 */
int us673_play_book_ring_peek(uint8_t *buf, int max_len)
{
    return play_ring_peek(buf, max_len);
}

/**
 * @brief 由播放任务消费有声书播放环头部数据。
 * @param len 需要消费的书流字节数。
 * @return 无返回值。
 */
void us673_play_book_ring_drop(int len)
{
    play_ring_drop(len);
}

/**
 * @brief 在有足够空间时把书流恢复前导数据插到播放环头部。
 * @param data 待前插的书流恢复数据地址。
 * @param len 待前插的数据字节数。
 * @return true 表示前插成功，false 表示参数或容量不足。
 */
bool us673_play_book_ring_prepend(const uint8_t *data, int len)
{
    return play_ring_prepend(data, len);
}

/**
 * @brief 把有声书模块实际写入的字节数计入本轮输入统计。
 * @param len 计入输入统计的数据字节数。
 * @return 无返回值。
 */
void us673_play_book_stat_add_in(int len)
{
    s_play.stat.in += len;
}

/**
 * @brief 为有声书预缓冲启动最长等待定时器。
 * @return 无返回值。
 */
void us673_play_book_prebuffer_timer_arm(void)
{
    prebuf_timer_arm_locked();
}

/**
 * @brief 取消有声书预缓冲定时器。
 * @return 无返回值。
 */
void us673_play_book_prebuffer_timer_disarm(void)
{
    prebuf_timer_disarm_locked();
}

/**
 * @brief 书流状态变化后立即重试服务已暂存的 GET。
 * @return 无返回值。
 */
void us673_play_book_serve_get(void)
{
    play_serve_get_locked();
}

/**
 * @brief 书流状态变化后尝试解除半双工上行阻塞。
 * @return 无返回值。
 */
void us673_play_book_release_uplink(void)
{
    cloud_try_release_uplink();
}

/**
 * @brief 在播放任务内发送有声书 END，成功后复位播放环和流控制状态。
 * @return true 表示结束帧已发送或无需发送且状态已复位，false 表示发送失败。
 */
bool us673_play_book_force_end_core(void)
{
    /* CIAS 控制帧发送选项 */
    cias_send_options_t options =
    {
        .wait_ticks = pdMS_TO_TICKS(PLAY_CTRL_CIAS_WAIT_MS),
    };
    /* 条件一：尚未发送结束帧；条件二：本次结束帧发送失败。 */
    if (!s_play.stream.end_sent &&
        !cias_send(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL, &options))
    {
        return false;
    }
    play_ring_reset();
    drain_wdt_disarm();
    prebuf_timer_disarm_locked();
    s_play.state = PLAY_IDLE;
    s_play.started = false;
    s_play.stream.parked_get = false;
    s_play.stream.tts_done = false;
    s_play.stream.end_sent = false;
    s_play.stream.hd_block = false;
    return true;
}

/**
 * @brief 为指定所有权代次重发中断命令，成功后重建书流播放状态。
 *
 * 只发中断、不发启动：本函数会把播放环清空并回到 IDLE，此时对端没有任何数据可取，
 * 提前发 START 只会让它空转 GET（应答不到就反复重发），直到重新灌满数据才恢复。
 * 起播统一交给 play_start_locked() 在"数据已可拉取"时发出。
 * @param owner_gen 恢复命令绑定的播放器所有权代次。
 * @return true 表示中断命令已发送，false 表示发送失败。
 */
bool us673_play_book_recover_core(uint32_t owner_gen)
{
    /* CIAS 控制帧发送选项 */
    cias_send_options_t options =
    {
        .owner_fixed = true,
        .owner_gen = owner_gen,
        .wait_ticks = pdMS_TO_TICKS(PLAY_CTRL_CIAS_WAIT_MS),
    };
    /* 条件：播放中断发送失败。 */
    if (!cias_send(BYLE_CODEC_INTERRUPT_TTS_PLAY, DEF_FILL, 0, NULL, &options))
    {
        return false;
    }
    s_play.state = PLAY_IDLE;
    s_play.started = false;
    play_ring_reset();
    drain_wdt_disarm();
    prebuf_timer_disarm_locked();
    s_play.stream.parked_get = false;
    s_play.stream.end_sent = false;
    s_play.stream.tts_done = false;
    return true;
}

/**
 * @brief 提示音结束后按播放环余量恢复书流；有数据时重新发送 START。
 * @return 无返回值。
 */
void us673_play_book_restore_core(void)
{
    s_play.started = s_play.ring.used > 0;
    s_play.state = s_play.started ? PLAY_CLOUD : PLAY_IDLE;
    /* 条件：播放环仍有书流数据，需要重新发送启动命令。 */
    if (s_play.started)
    {
        (void)cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL, NULL);
    }
}

/**
 * @brief 投递带请求序号的产测模式切换，由播放任务完成确认。
 * @param mode 待应用的产测模式。
 * @param sync_id 同步请求序号。
 * @return true 表示产测控制已入队，false 表示队列不可用或投递失败。
 */
bool us673_play_factory_post_ctrl(int mode, uint32_t sync_id)
{
    /* 条件：播放消息队列尚未创建。 */
    if (!s_play.msg_queue)
    {
        return false;
    }
    /* 待投递的播放消息 */
    play_msg_t msg =
    {
        .type = PM_CTRL,
        .ctrl = PC_FACTORY_APPLY,
        .arg = (uint32_t)mode,
        .sync_id = sync_id,
    };
    return xQueueSend(s_play.msg_queue, &msg, pdMS_TO_TICKS(PLAY_POST_WAIT_MS)) == pdTRUE;
}

/**
 * @brief 非阻塞投递产测回环数据，非法长度或 OTA 期间拒绝。
 * @param data 待投递的产测回环数据地址。
 * @param len 产测回环数据字节数。
 * @return true 表示数据已入队，false 表示状态、长度或队列不可用。
 */
bool us673_play_factory_feed(const uint8_t *data, uint16_t len)
{
    /* 条件一：OTA 正在运行；条件二：数据为空；条件三：长度超过单条消息容量。 */
    if (drv_us673_is_ota_running() || len == 0 || len > PLAY_DATA_MAX_LEN)
    {
        return false;
    }
    return engine_post(PM_FEED, PLAY_FEED_FACTORY, 0, data, len);
}

/* ── 8 播放任务 ────────────────────────────────────────────────────────────── */

/**
 * @brief 在播放任务空闲间隙推进提示音超时状态机。
 * @return 无返回值。
 */
static void engine_tick(void)
{
    us673_prompt_tick();
}

/**
 * @brief 播放引擎主循环：串行消费消息，并在每轮后推进提示音超时。
 * @param arg 任务入口上下文，本函数不使用。
 * @return 无返回值。
 */
static void play_engine_task(void *arg)
{

    (void)arg;
    play_msg_t msg; /* 当前消费的播放消息 */
    while (us673_running())
    {
        /* 阶段一：限时等待消息；空闲超时也必须推进提示音定时状态。 */
        /* 条件：本轮等待未收到播放消息。 */
        if (xQueueReceive(s_play.msg_queue, &msg, pdMS_TO_TICKS(PLAY_ENGINE_IDLE_MS)) != pdPASS)
        {
            engine_tick();
            continue;
        }
        /* 阶段二：按消息类型调用对应处理器，所有共享播放状态均在本任务内更新。 */
        switch (msg.type)
        {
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
            engine_ctrl(msg.ctrl, msg.arg, msg.sync_id);
            break;
        case PM_PROMPT:
            us673_prompt_engine_request(msg.data, msg.len);
            break;
        default:
            break;
        }
        /* 阶段三：消息处理完成后检查提示音阶段期限。 */
        engine_tick();
    }
    vTaskSuspend(NULL);
}

/* ── 9 入口链：初始化 → 启动 → 释放 ───────────────────────────────────────────────── */

/* 分配播放环、发送缓冲、播放消息队列和同步对象，并初始化两个子模块。 */
static esp_err_t play_alloc_resources(void)
{
    s_test_play.done = xSemaphoreCreateBinary();
    s_test_play.control_lock = xSemaphoreCreateMutex();
    s_play.ring.buf = app_mem_alloc_psram(PLAY_RING_BUF_SIZE);
    s_play.send_scratch = app_mem_alloc_psram(CIAS_MAX_DATA_LEN);
    s_play.msg_queue =
        xQueueCreateWithCaps(PLAY_MSG_QUEUE_LEN, sizeof(play_msg_t), MALLOC_CAP_SPIRAM);
    /* 条件一：播放环分配失败；条件二：发送缓冲分配失败；条件三：消息队列创建失败；
     * 条件四：完成信号量创建失败；条件五：控制锁创建失败；
     * 条件六：有声书子模块初始化失败；条件七：提示音子模块初始化失败。 */
    if (!s_play.ring.buf || !s_play.send_scratch || !s_play.msg_queue || !s_test_play.done ||
        !s_test_play.control_lock || us673_book_init() != ESP_OK || us673_prompt_init() != ESP_OK)
    {
        us673_play_deinit();
        return ESP_ERR_NO_MEM;
    }
    app_mem_pool_register("us673_play_ring", s_play.ring.buf, PLAY_RING_BUF_SIZE);
    return ESP_OK;
}

/* 创建云播放结束等待看门狗和书流预缓冲定时器。 */
static esp_err_t play_create_timers(void)
{
    /* 结束等待看门狗创建参数 */
    esp_timer_create_args_t drain_wdt_args =
    {
        .callback = drain_wdt_cb,
        .name = "us673_drain_wdt"
    };
    /* 预缓冲定时器创建参数 */
    esp_timer_create_args_t prebuf_timer_args =
    {
        .callback = prebuf_timer_cb,
        .name = "us673_prebuf"
    };
    /* 条件一：结束等待看门狗创建失败；条件二：预缓冲定时器创建失败。 */
    if (esp_timer_create(&drain_wdt_args, &s_play.drain_wdt) != ESP_OK ||
        esp_timer_create(&prebuf_timer_args, &s_play.prebuf_timer) != ESP_OK)
    {
        us673_play_deinit();
        return ESP_FAIL;
    }
    return ESP_OK;
}

/**
 * @brief 分配播放环、发送缓冲、消息队列、同步对象、子模块和软件定时器。
 * @return ESP_OK 表示初始化成功，ESP_ERR_NO_MEM 表示资源分配失败，ESP_FAIL 表示定时器创建失败。
 */
esp_err_t us673_play_init(void)
{
    memset(&s_test_play, 0, sizeof(s_test_play));
    memset(&s_play, 0, sizeof(s_play));

    esp_err_t err = play_alloc_resources();
    /* 条件：资源分配或子模块初始化失败；失败时资源已在内部释放。 */
    if (err != ESP_OK)
    {
        return err;
    }
    return play_create_timers();
}

/**
 * @brief 按统一任务规格启动唯一的播放引擎任务。
 * @return ESP_OK 表示任务创建成功，其余值表示创建失败。
 */
esp_err_t us673_play_start(void)
{
    /* 播放引擎任务规格 */
    app_task_spec_t play_spec =
    {
        .name = "play_engine",
        .fn = play_engine_task,
        .stack_bytes = APP_TASK_STACK_CIAS_PROMPT,
        .priority = APP_TASK_PRIO_CIAS_PROMPT,
        .core_id = APP_TASK_CORE_ANY,
        .caps = MALLOC_CAP_SPIRAM,
    };
    return app_task_create(&play_spec, NULL, &s_play.task);
}

/* 停止播放任务，并停掉、删掉两个软件定时器。 */
static void play_stop_task_and_timers(void)
{
    /* 条件：播放引擎任务已创建。 */
    if (s_play.task)
    {
        vTaskDelete(s_play.task);
        s_play.task = NULL;
    }
    /* 条件：结束等待看门狗已创建。 */
    if (s_play.drain_wdt)
    {
        esp_timer_stop(s_play.drain_wdt);
        esp_timer_delete(s_play.drain_wdt);
        s_play.drain_wdt = NULL;
    }
    /* 条件：预缓冲定时器已创建。 */
    if (s_play.prebuf_timer)
    {
        esp_timer_stop(s_play.prebuf_timer);
        esp_timer_delete(s_play.prebuf_timer);
        s_play.prebuf_timer = NULL;
    }
}

/* 释放播放缓冲、消息队列和两套同步对象。 */
static void play_free_resources(void)
{
    /* 条件：播放消息队列已创建。 */
    if (s_play.msg_queue)
    {
        vQueueDeleteWithCaps(s_play.msg_queue);
        s_play.msg_queue = NULL;
    }
    /* 条件：CIAS 发送缓冲已分配。 */
    if (s_play.send_scratch)
    {
        app_mem_free(s_play.send_scratch);
        s_play.send_scratch = NULL;
    }
    /* 条件：测试播放完成信号量已创建。 */
    if (s_test_play.done)
    {
        vSemaphoreDelete(s_test_play.done);
        s_test_play.done = NULL;
    }
    /* 条件：测试播放控制锁已创建。 */
    if (s_test_play.control_lock)
    {
        vSemaphoreDelete(s_test_play.control_lock);
        s_test_play.control_lock = NULL;
    }
    /* 条件：播放环缓冲已分配。 */
    if (s_play.ring.buf)
    {
        app_mem_free(s_play.ring.buf);
        s_play.ring.buf = NULL;
    }
}

/**
 * @brief 停止播放任务和定时器，并释放提示音、书流、同步对象及播放缓冲资源。
 * @return 无返回值。
 */
void us673_play_deinit(void)
{
    play_stop_task_and_timers();
    us673_prompt_deinit();
    us673_book_deinit();
    play_free_resources();
}
