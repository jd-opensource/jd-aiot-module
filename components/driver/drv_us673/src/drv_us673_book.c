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

#include <string.h>

#include "app_mem.h"
#include "esp_timer.h"
#include "joyinside_log.h"

/* 日志标签：标识有声书适配模块的日志来源。 */
static const char *TAG = "us673_book";

/* 恢复暂存区要占的字节数：一个流首扫描窗口加一帧上限。 */
#define BOOK_RESUME_SCRATCH_SIZE (BOOK_LEAD_SCAN_MAX + BOOK_MP3_FRAME_MAX)

/* 重新对齐至少要扫到的字节数：两个最小 MP3 帧头。 */
#define BOOK_RESUME_MIN_SCAN_BYTES 8

/* 同步书流控制结果的最长等待时间，单位毫秒。 */
#define BOOK_CTRL_WAIT_TIMEOUT_MS 1000

/* MP3 帧头里决定帧长的字段。 */
typedef struct
{
    int ver;   /* MPEG 版本编码：3=MPEG-1，2=MPEG-2，0=MPEG-2.5，1 为保留值 */
    int layer; /* 层编码：1 表示 Layer III */
    int bri;   /* 码率索引：0 空闲，15 非法 */
    int sri;   /* 采样率索引：3 为保留值 */
    int pad;   /* 帧填充位：0 或 1 */
} book_mp3_head_t;

/* MPEG-1 Layer III 码率表，单位 kbps，下标为码率索引。 */
static const int k_book_mp3_kbps_mpeg1[16] =
{
    0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0
};

/* MPEG-2/2.5 Layer III 码率表，单位 kbps，下标为码率索引。 */
static const int k_book_mp3_kbps_mpeg2[16] =
{
    0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0
};

/* MPEG-1 采样率表，单位 Hz，下标为采样率索引。 */
static const int k_book_mp3_hz_mpeg1[4] =
{
    44100, 48000, 32000, 0
};

/* MPEG-2 采样率表，单位 Hz，下标为采样率索引。 */
static const int k_book_mp3_hz_mpeg2[4] =
{
    22050, 24000, 16000, 0
};

/* MPEG-2.5 采样率表，单位 Hz，下标为采样率索引。 */
static const int k_book_mp3_hz_mpeg25[4] =
{
    11025, 12000, 8000, 0
};

/* 有声书播放的私有运行状态。 */
static struct
{
    bool book_eof;                  /* 章节数据已写完 */
    bool underrun;                  /* 已记下欠载，等待缓冲回到阈值 */
    bool drain_timed_out;           /* 排空等待已超时 */
    volatile bool is_book;          /* 当前轮次为书流 */
    bool book_lead_pending;         /* 正在等待可信的双帧边界 */
    int book_skip;                  /* 还要跳过的 ID3 字节数 */
    bool prebuffering;              /* 正在预缓冲 */
    int prebuffer_target;           /* 预缓冲目标字节数 */
    int64_t prebuf_since;           /* 预缓冲开始时间 */
    bool followup_mic;              /* 播完后要重新打开麦克风 */
    uint8_t book_lead_buf[BOOK_LEAD_SCAN_MAX]; /* 流首扫描缓存 */
    int book_lead_len;              /* 流首缓存里的字节数 */
    uint8_t *resume_buf;            /* 提示音结束后重新对齐用的暂存区 */
    SemaphoreHandle_t ctrl_mutex;   /* 串行等待书流控制结果 */
    SemaphoreHandle_t ctrl_done;    /* 书流控制完成信号 */
    uint32_t ctrl_seq;              /* 书流控制请求序号 */
    volatile uint32_t ctrl_done_seq; /* 最近完成请求的序号 */
    volatile bool ctrl_status;      /* 最近一次书流控制的结果 */
} s_book;

/* 判断四字节帧头前两位是不是 MP3 同步字。 */
static bool book_mp3_is_sync(const uint8_t *h)
{
    return h[0] == 0xFF && (h[1] & 0xE0) == 0xE0;
}

/* 从四字节帧头里取出影响帧长的字段。 */
static void book_mp3_head_parse(const uint8_t *h, book_mp3_head_t *head)
{
    head->ver = (h[1] >> 3) & 3;
    head->layer = (h[1] >> 1) & 3;
    head->bri = (h[2] >> 4) & 0xF;
    head->sri = (h[2] >> 2) & 3;
    head->pad = (h[2] >> 1) & 1;
}

/* 判断帧头字段组合是不是可解析的 Layer III 帧头。 */
static bool book_mp3_head_supported(const book_mp3_head_t *head)
{
    /* 前置条件：版本为保留值或不是 Layer III 时，帧头不受支持。 */
    if (head->ver == 1 || head->layer != 1)
    {
        return false;
    }
    /* 前置条件：码率索引空闲(0)或非法(15)时，帧头不受支持。 */
    if (head->bri == 0 || head->bri == 15)
    {
        return false;
    }
    return head->sri != 3;
}

/* 按 MPEG 版本和码率索引查码率，单位 kbps。 */
static int book_mp3_bitrate_kbps(int ver, int bri)
{
    return ver == 3 ? k_book_mp3_kbps_mpeg1[bri] : k_book_mp3_kbps_mpeg2[bri];
}

/* 按 MPEG 版本和采样率索引查采样率，单位 Hz。 */
static int book_mp3_sample_rate_hz(int ver, int sri)
{
    /* 第 1 步：MPEG-1 查 44.1k 表。 */
    if (ver == 3)
    {
        return k_book_mp3_hz_mpeg1[sri];
    }
    /* 第 2 步：MPEG-2 查 22.05k 表，MPEG-2.5 查 11.025k 表。 */
    return ver == 2 ? k_book_mp3_hz_mpeg2[sri] : k_book_mp3_hz_mpeg25[sri];
}

/* 解析单个 MP3 Layer III 帧长度；只读四字节帧头，不做解码。 */
static int book_mp3_frame_len(const uint8_t *h)
{
    book_mp3_head_t head; /* 帧头里影响帧长的字段 */

    /* 前置条件：同步字不成立时，这四字节够不成帧头。 */
    if (!book_mp3_is_sync(h))
    {
        return 0;
    }

    book_mp3_head_parse(h, &head);
    /* 前置条件：版本、层、码率或采样率索引任一非法时，帧头无效。 */
    if (!book_mp3_head_supported(&head))
    {
        return 0;
    }

    /* 第 1 步：查码率和采样率，任一查不到就算不出帧长。 */
    int kbps = book_mp3_bitrate_kbps(head.ver, head.bri); /* 码率，单位 kbps */
    int hz = book_mp3_sample_rate_hz(head.ver, head.sri); /* 采样率，单位 Hz */
    if (kbps == 0 || hz == 0)
    {
        return 0;
    }

    /* 第 2 步：按 MPEG 版本系数换算帧长，再加帧填充位。 */
    return (head.ver == 3 ? 144 : 72) * (kbps * 1000) / hz + head.pad;
}

/* 判断两帧参数是否一致，用来排除压缩数据里的假同步字。 */
static bool book_mp3_pair_matches(const uint8_t *first, const uint8_t *second)
{
    /* 前置条件：第二帧同步字不成立或帧长无效时，不是可靠帧对。 */
    if (!book_mp3_is_sync(second) || book_mp3_frame_len(second) <= 0)
    {
        return false;
    }
    /* 前置条件：版本或层不一致时，两帧参数不同。 */
    if ((first[1] & 0x1E) != (second[1] & 0x1E))
    {
        return false;
    }
    /* 前置条件：采样率索引不一致时，两帧参数不同。 */
    return (first[2] & 0x0C) == (second[2] & 0x0C);
}

/* 判断 offset 处是不是一对可信 MP3 帧；调用方保证 offset 后还有四字节以上。
 * 是则用 out_len 回传首帧长度。 */
static bool book_mp3_pair_is_trusted(const uint8_t *buf, int len, int offset, int *out_len)
{
    int f1 = book_mp3_frame_len(&buf[offset]); /* 当前候选位置的首帧长度 */

    /* 前置条件：首帧长度无效或超过上限时，候选位置不可信。 */
    if (f1 <= 0 || f1 > BOOK_MP3_FRAME_MAX)
    {
        return false;
    }
    /* 前置条件：按首帧长度推导后读不到第二帧头时，候选位置不可信。 */
    if (offset + f1 + 3 > len)
    {
        return false;
    }
    /* 前置条件：第二帧与首帧参数不一致时，候选位置不可信。 */
    if (!book_mp3_pair_matches(&buf[offset], &buf[offset + f1]))
    {
        return false;
    }

    *out_len = f1;
    return true;
}

/* 在扫描窗口里找第一对可信 MP3 帧；找到返回首帧长度，否则返回 0。 */
static int book_find_frame_pair(const uint8_t *buf, int len, int *out_fs)
{
    int fs = 0; /* 当前候选帧头的扫描偏移 */

    /* 逐字节找同步字，命中后再验证是不是成对帧。 */
    while (fs < len - 1)
    {
        int f1 = 0; /* 候选位置的帧长度 */

        /* 同步字不成立时，跳到下一字节继续找。 */
        if (!book_mp3_is_sync(&buf[fs]))
        {
            fs++;
            continue;
        }
        /* 剩余字节不够一个帧头时，后面不会再有可信帧对。 */
        if (fs > len - 4)
        {
            break;
        }
        /* 候选位置成对帧成立时，回传偏移并结束扫描。 */
        if (book_mp3_pair_is_trusted(buf, len, fs, &f1))
        {
            *out_fs = fs;
            return f1;
        }
        fs++;
    }
    return 0;
}

/* 解析完整 ID3v2 头声明的总占用长度；数据不足、签名不符或版本非法时返回 0。 */
static int book_id3v2_len(const uint8_t *data, int len)
{
    /* 前置条件：数据不足十字节或 ID3 签名不符时，头部无效。 */
    if (len < 10 || data[0] != 'I' || data[1] != 'D' || data[2] != '3')
    {
        return 0;
    }
    /* 前置条件：版本字节为 0xFF 或低于 2 时，头部无效。 */
    if (data[3] == 0xFF || data[3] < 2)
    {
        return 0;
    }

    /* 第 1 步：标签主体长度是四字节 synchsafe 编码。 */
    int size = ((data[6] & 0x7F) << 21) | ((data[7] & 0x7F) << 14) |
               ((data[8] & 0x7F) << 7) | (data[9] & 0x7F); /* 标签主体字节数 */

    /* 第 2 步：十字节头部加主体长度，footer 标志置位时再加十字节尾部。 */
    return 10 + size + ((data[5] & 0x10) ? 10 : 0);
}

/* 识别并跨分片跳过 ID3v2 标签；当前分片被标签吃完时返回 false。 */
static bool book_lead_skip_id3(const uint8_t **data, int *len)
{
    /* 第 1 步：流首缓存还空时，用当前分片头部识别标签总长。 */
    if (s_book.book_skip == 0 && s_book.book_lead_len == 0 && *len >= 10)
    {
        int tag = book_id3v2_len(*data, *len); /* 解析出的标签总字节数 */

        /* 标签有效时，记下还要跳过的字节数，后续分片接着跳过。 */
        if (tag > 0)
        {
            s_book.book_skip = tag;
            joyinside_log_info(TAG, "Audiobook ID3v2 tag %d bytes, skip", s_book.book_skip);
        }
    }

    /* 前置条件：没有待跳过字节时，当前分片全部留给后续步骤。 */
    if (s_book.book_skip <= 0)
    {
        return *len > 0;
    }

    /* 第 2 步：先消费当前分片里的标签字节，再决定还有没有数据要送。 */
    int skip = *len > s_book.book_skip ? s_book.book_skip : *len; /* 本分片跳过的字节数 */
    *data += skip;
    *len -= skip;
    s_book.book_skip -= skip;
    return *len > 0;
}

/* 扫描窗口满了仍没找到可信帧对：把缓存原样送出，交给解码器自己容错。 */
static int book_lead_write_untrusted_raw(void)
{
    int written = s_book.book_lead_len; /* 原样送出的字节数 */

    joyinside_log_warn(TAG, "Audiobook lead scan window exhausted, feed raw");
    us673_play_book_ring_write(s_book.book_lead_buf, written);
    s_book.book_lead_len = 0;
    s_book.book_lead_pending = false;
    return written;
}

/* 缓存里出现可信帧对：丢弃帧前残片再送出真实帧。
 * 不伪造同参数静音帧：静音会把续播接缝撑成一段空白（48kHz/128kbps 下 3 帧约 72ms），
 * 且真实首帧的比特储备回指全零数据会让首帧发闷。续播改由取数侧回退若干字节预热解码器。 */
static int book_lead_write_aligned(void)
{
    int frame_start = 0; /* 可信首帧在缓存里的偏移 */
    int frame_len = book_find_frame_pair(s_book.book_lead_buf, s_book.book_lead_len, &frame_start);
    int written = 0;     /* 本次送进播放环的字节数 */

    /* 前置条件：没找到可信帧对时，继续攒数据。 */
    if (frame_len <= 0)
    {
        return 0;
    }

    written = s_book.book_lead_len - frame_start;
    us673_play_book_ring_write(s_book.book_lead_buf + frame_start, written);
    joyinside_log_info(TAG, "Audiobook lead aligned, drop=%d frame=%d", frame_start, frame_len);
    s_book.book_lead_len = 0;
    s_book.book_lead_pending = false;
    return written;
}

/* 把流首分片攒进扫描缓存，直到找到可信帧对或窗口耗尽；返回送进播放环的字节数。 */
static int book_lead_scan(const uint8_t **data, int *len)
{
    int written = 0; /* 扫描阶段送进播放环的字节数 */

    /* 流首还在等可信帧对时，继续按剩余空间攒数据。 */
    while (s_book.book_lead_pending && *len > 0)
    {
        int room = BOOK_LEAD_SCAN_MAX - s_book.book_lead_len; /* 缓存剩余空间 */

        /* 第 1 步：缓存没有余量时，原样送出并结束扫描。 */
        if (room <= 0)
        {
            written += book_lead_write_untrusted_raw();
            break;
        }
        /* 第 2 步：把当前分片尽量塞进缓存。 */
        int n = *len > room ? room : *len; /* 本轮复制进缓存的字节数 */
        memcpy(s_book.book_lead_buf + s_book.book_lead_len, *data, n);
        s_book.book_lead_len += n;
        *data += n;
        *len -= n;
        /* 第 3 步：缓存里凑出可信帧对时就送出真实帧。 */
        written += book_lead_write_aligned();
    }
    return written;
}

/* 流首对齐后，把分片剩余字节直接送进播放环；返回送出的字节数。 */
static int book_lead_write_rest(const uint8_t *data, int len)
{
    /* 前置条件：分片已无剩余字节时，不写播放环。 */
    if (len <= 0)
    {
        return 0;
    }
    us673_play_book_ring_write(data, len);
    return len;
}

/* 处理章节流首：先跨分片跳过 ID3v2，再找可信帧对，之后的剩余数据直接进播放环。 */
static int book_lead_feed(const uint8_t *data, int len)
{
    int written = 0; /* 本次送进播放环的字节数 */

    /* 第 1 步：先按 ID3v2 标签长度跳过标签字节。 */
    if (!book_lead_skip_id3(&data, &len))
    {
        return 0;
    }

    /* 第 2 步：凑出可信帧对之前，流首数据先压在扫描缓存里。 */
    written += book_lead_scan(&data, &len);

    /* 第 3 步：首部对齐完成后，剩余分片直接进播放环。 */
    written += book_lead_write_rest(data, len);
    return written;
}

/* 算本次重新对齐最多能扫多少字节；数据不足或暂存区缺失时返回 0。 */
static int book_resume_scan_len(void)
{
    /* 前置条件：恢复暂存区不存在时，没有地方放窥视出来的数据。 */
    if (!s_book.resume_buf)
    {
        return 0;
    }

    int scan_len = us673_play_book_ring_used(); /* 环里现有的可扫字节数 */

    /* 前置条件：不足两个最小帧头时，扫不出帧对。 */
    if (scan_len < BOOK_RESUME_MIN_SCAN_BYTES)
    {
        return 0;
    }
    return scan_len > BOOK_LEAD_SCAN_MAX ? BOOK_LEAD_SCAN_MAX : scan_len;
}

/* 用可信帧的真实帧头加全零负载构造静音帧，写在恢复暂存区开头。 */
static void book_build_silence_frames(int frame_start, int frame_len)
{
    uint8_t header[4]; /* 可信帧的帧头，保证静音帧的采样率和码率一致 */

    memcpy(header, s_book.resume_buf + frame_start, sizeof(header));
    for (int i = 0; i < BOOK_SILENCE_FRAMES; i++)
    {
        uint8_t *frame = s_book.resume_buf + i * frame_len; /* 当前要填的静音帧 */
        memcpy(frame, header, sizeof(header));
        memset(frame + sizeof(header), 0, frame_len - sizeof(header));
    }
}

/* 在播放环首前插若干静音帧；插不进去只告警，不影响后续恢复。 */
static void book_resume_prepend_silence(int frame_start, int frame_len)
{
    int silence_len = frame_len * BOOK_SILENCE_FRAMES; /* 前插静音的总字节数 */

    /* 第 1 步：用真实帧头构造全零静音帧。 */
    book_build_silence_frames(frame_start, frame_len);

    /* 前置条件：静音前导插不进环首时，放弃本次静音对齐。 */
    if (!us673_play_book_ring_prepend(s_book.resume_buf, silence_len))
    {
        joyinside_log_warn(TAG, "Audiobook resume silence prepend failed");
        return;
    }

    /* 第 2 步：把前插的静音计入播放统计并记录对齐结果。 */
    us673_play_book_stat_add_in(silence_len);
    joyinside_log_info(TAG, "Audiobook resume aligned, drop=%d frame=%d silence=%d",
                       frame_start, frame_len, BOOK_SILENCE_FRAMES);
}

/* 提示音抢占结束后重新对齐书流缓冲：丢掉半帧残片，再在环首前插静音帧。 */
static void book_align_prompt_resume(void)
{
    int scan_len = book_resume_scan_len(); /* 本次最多扫描的字节数 */

    /* 前置条件：环内数据不足或暂存区缺失时，无法重新对齐。 */
    if (scan_len <= 0)
    {
        return;
    }

    /* 第 1 步：只窥视不消费，在窗口里找可信帧对。 */
    scan_len = us673_play_book_ring_peek(s_book.resume_buf, scan_len);
    int frame_start = 0; /* 可信首帧在暂存区里的偏移 */
    int frame_len = book_find_frame_pair(s_book.resume_buf, scan_len, &frame_start);
    /* 前置条件：找不到可信帧对时，保留环里原有数据。 */
    if (frame_len <= 0)
    {
        joyinside_log_warn(TAG, "Audiobook resume frame not found, feed raw");
        return;
    }

    /* 第 2 步：丢掉可信帧之前的半帧残片，让解码器从整帧开始。 */
    if (frame_start > 0)
    {
        us673_play_book_ring_drop(frame_start);
    }

    /* 第 3 步：环首前插静音帧，避免解码器从半帧恢复时爆音。 */
    book_resume_prepend_silence(frame_start, frame_len);
}

/* 初始化有声书私有状态、恢复对齐暂存区和同步控制原语。 */
/**
 * 功能：初始化有声书私有资源。
 * 参数：无。
 * 返回值：成功为 ESP_OK，资源不足为 ESP_ERR_NO_MEM。
 */
esp_err_t us673_book_init(void)
{
    memset(&s_book, 0, sizeof(s_book));
    s_book.resume_buf = app_mem_alloc_psram(BOOK_RESUME_SCRATCH_SIZE);
    s_book.ctrl_mutex = xSemaphoreCreateMutex();
    s_book.ctrl_done = xSemaphoreCreateBinary();
    /* 业务条件：恢复缓存、控制互斥量或完成信号量任一创建失败时，释放资源并报错。 */
    if (!s_book.resume_buf || !s_book.ctrl_mutex || !s_book.ctrl_done)
    {
        us673_book_deinit();
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/* 释放同步原语与 PSRAM 暂存区；允许在部分初始化失败后调用。 */
/**
 * 功能：释放有声书私有资源。
 * 参数：无。
 * 返回值：无返回值。
 */
void us673_book_deinit(void)
{
    /* 业务条件：控制完成信号量已创建时，删除并清空句柄。 */
    if (s_book.ctrl_done)
    {
        vSemaphoreDelete(s_book.ctrl_done);
        s_book.ctrl_done = NULL;
    }
    /* 业务条件：控制互斥量已创建时，删除并清空句柄。 */
    if (s_book.ctrl_mutex)
    {
        vSemaphoreDelete(s_book.ctrl_mutex);
        s_book.ctrl_mutex = NULL;
    }
    /* 业务条件：恢复缓存已分配时，释放并清空指针。 */
    if (s_book.resume_buf)
    {
        app_mem_free(s_book.resume_buf);
        s_book.resume_buf = NULL;
    }
}

/* 同步执行必须获知结果的书流控制。
 * ctrl_mutex 保证同一时刻只有一个等待者；递增序号用于过滤迟到确认。消息仍由
 * play_engine 串行执行，调用线程最多等待 1 秒，不直接修改播放器状态。 */
/**
 * 功能：投递书流控制并同步等待结果。
 * 参数：ctrl：控制命令。
 * 参数：arg：控制参数。
 * 返回值：成功为 true，否则为 false。
 */
static bool book_ctrl_wait(uint16_t ctrl, uint32_t arg)
{
    /* 业务条件：US673 未运行、互斥量不存在或完成信号量不存在时，不能同步控制。 */
    if (!us673_running() || !s_book.ctrl_mutex || !s_book.ctrl_done)
    {
        return false;
    }
    xSemaphoreTake(s_book.ctrl_mutex, portMAX_DELAY);
    (void)xSemaphoreTake(s_book.ctrl_done, 0);
    /* 变量说明：当前同步控制请求序号。 */
    uint32_t seq = ++s_book.ctrl_seq;
    /* 变量说明：同步控制是否投递成功。 */
    bool posted = us673_play_book_post_ctrl_sync(ctrl, arg, seq);
    /* 变量说明：请求是否按时收到完成信号。 */
    bool done = posted && xSemaphoreTake(s_book.ctrl_done, pdMS_TO_TICKS(1000)) == pdTRUE;
    /* 变量说明：同步控制的最终有效结果。 */
    bool ok = done && s_book.ctrl_done_seq == seq && s_book.ctrl_status;
    xSemaphoreGive(s_book.ctrl_mutex);
    return ok;
}

/* 由 play_engine 回填同步控制结果，并唤醒等待相同序号的调用者。 */
/**
 * 功能：回填同步控制结果并唤醒等待者。
 * 参数：seq：完成请求序号。
 * 参数：status：执行结果。
 * 返回值：无返回值。
 */
void us673_book_ctrl_complete(uint32_t seq, bool status)
{
    /* 业务条件：序号为零或完成信号量不存在时，忽略完成通知。 */
    if (seq == 0 || !s_book.ctrl_done)
    {
        return;
    }
    s_book.ctrl_status = status;
    s_book.ctrl_done_seq = seq;
    xSemaphoreGive(s_book.ctrl_done);
}

/* 校验书流分片长度和 OTA 互斥条件，并按序投递给 play_engine。 */
/**
 * 功能：校验并投递书流数据。
 * 参数：data：待投递数据。
 * 参数：len：数据字节数。
 * 返回值：投递成功为 true，否则为 false。
 */
bool drv_us673_play_feed_book(const uint8_t *data, int len)
{
    /* 业务条件：OTA 运行中、长度非正或长度超过单包上限时，拒绝书流分片。 */
    if (drv_us673_is_ota_running() || len <= 0 || len > PLAY_DATA_MAX_LEN)
    {
        return false;
    }
    /* 与SET_BOOK进入同一队列，由actor按序校验书流归属，避免首包竞态。 */
    return us673_play_book_post_feed(data, (uint16_t)len);
}

/* 同步要求 play_engine 强制结束当前书流；返回控制动作是否确认成功。 */
/**
 * 功能：同步强制结束当前书流。
 * 参数：无。
 * 返回值：确认成功为 true，否则为 false。
 */
bool drv_us673_book_force_end(void)
{
    return book_ctrl_wait(PC_FORCE_END, 0);
}

/* 在书流仍持有播放器时同步请求恢复，并绑定当前 owner 代际防止误恢复。 */
/**
 * 功能：同步恢复仍持有播放器的书流。
 * 参数：无。
 * 返回值：恢复成功为 true，否则为 false。
 */
bool drv_us673_book_recover(void)
{
    /* 业务条件：书流未持有播放器通道时，不执行该控制。 */
    if (!drv_us673_book_owns_player())
    {
        joyinside_log_warn(TAG, "book recover skipped: channel not held by book");
        return false;
    }
    return book_ctrl_wait(PC_RECOVER, play_owner_generation());
}

/* 异步切换后续播放数据是否属于有声书，由 play_engine 顺序生效。 */
/**
 * 功能：设置后续播放数据的书流属性。
 * 参数：is_book：是否切换为书流。
 * 返回值：投递成功为 true，否则为 false。
 */
bool drv_us673_set_book(bool is_book)
{
    return us673_play_book_post_ctrl(PC_SET_BOOK, is_book ? 1U : 0U);
}

/* 设置书流起播及欠载恢复的预缓冲阈值，并限制在播放环高水位以内。 */
/**
 * 功能：设置书流预缓冲阈值。
 * 参数：bytes：期望预缓冲字节数。
 * 返回值：无返回值。
 */
void drv_us673_set_book_prebuffer_bytes(int bytes)
{
    /* 业务条件：阈值非正时，使用默认预缓冲字节数。 */
    if (bytes <= 0)
    {
        bytes = DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES;
    }
    /* 业务条件：否则阈值超过播放环高水位时，限制为高水位。 */
    else if (bytes > DRV_US673_PLAY_RING_HIGH_WATER_BYTES)
    {
        bytes = DRV_US673_PLAY_RING_HIGH_WATER_BYTES;
    }
    us673_play_book_post_ctrl(PC_SET_PREBUF, (uint32_t)bytes);
}

/* 标记本轮书后回复完成时需要恢复麦克风。 */
/**
 * 功能：标记书后回复完成时恢复麦克风。
 * 参数：无。
 * 返回值：无返回值。
 */
void drv_us673_arm_book_followup(void)
{
    us673_play_book_post_ctrl(PC_ARM_FOLLOWUP, 0);
}

/* 清除书后回复完成开麦标记，防止旧轮次影响后续播放。 */
/**
 * 功能：清除书后回复开麦标记。
 * 参数：无。
 * 返回值：无返回值。
 */
void drv_us673_clear_book_followup(void)
{
    us673_play_book_post_ctrl(PC_CLEAR_FOLLOWUP, 0);
}

/* 返回当前 play_engine 轮次是否被标记为有声书流。 */
/**
 * 功能：查询当前轮次是否为书流。
 * 参数：无。
 * 返回值：是书流为 true，否则为 false。
 */
bool drv_us673_is_book(void)
{
    return s_book.is_book;
}

/* 同时检查书流标记和播放器通道所有权，判断书流能否执行恢复或强制结束。 */
/**
 * 功能：查询书流是否持有播放器。
 * 参数：无。
 * 返回值：持有时为 true，否则为 false。
 */
bool drv_us673_book_owns_player(void)
{
    return s_book.is_book && us673_play_book_channel_owned();
}

/* 通知 play_engine 当前章节数据已全部提交，随后由播放环继续排空。 */
/**
 * 功能：通知章节数据已全部提交。
 * 参数：无。
 * 返回值：投递成功为 true，否则为 false。
 */
bool drv_us673_book_all_sent(void)
{
    return us673_play_book_post_ctrl(PC_BOOK_ALL_SENT, 0);
}

/* 返回最近一次书流排空是否因等待超时而结束。 */
/**
 * 功能：查询最近书流排空是否超时。
 * 参数：无。
 * 返回值：超时为 true，否则为 false。
 */
bool drv_us673_book_drain_timed_out(void)
{
    return s_book.drain_timed_out;
}

/* 在 play_engine 中写入书流首部分片，并返回本次真正进入播放环的字节数。 */
/**
 * 功能：处理并写入书流首部分片。
 * 参数：data：书流首部分片。
 * 参数：len：分片字节数。
 * 返回值：实际写入播放环的字节数。
 */
int us673_book_write_lead(const uint8_t *data, int len)
{
    return book_lead_feed(data, len);
}

/* 返回流首是否仍在等待可靠 MP3 双帧边界。 */
/**
 * 功能：查询流首是否仍等待双帧边界。
 * 参数：无。
 * 返回值：等待中为 true，否则为 false。
 */
bool us673_book_lead_pending(void)
{
    return s_book.book_lead_pending;
}

/* 返回章节上游是否已明确送完全部数据。 */
/**
 * 功能：查询章节数据是否全部提交。
 * 参数：无。
 * 返回值：已提交完为 true，否则为 false。
 */
bool us673_book_eof(void)
{
    return s_book.book_eof;
}

/* 在预缓冲阶段决定是否继续拦住 GET 供数。
 * 首次检查时启动最长等待计时器；达到目标字节、章节已 EOF，或等待超时且已有可播数据
 * 时解除拦截。超时降级允许小缓冲起播，避免短章节或慢网络永久等待。 */
/**
 * 功能：判断预缓冲是否继续拦截供数。
 * 参数：ring_used：播放环已有字节数。
 * 返回值：继续等待为 true，可供数为 false。
 */
bool us673_book_prebuffer_hold(int ring_used)
{
    /* 业务条件：当前不是书流或不在预缓冲阶段时，无需拦截供数。 */
    if (!s_book.is_book || !s_book.prebuffering)
    {
        return false;
    }
    /* 业务条件：尚未记录预缓冲起点时，启动本轮计时。 */
    if (s_book.prebuf_since == 0)
    {
        s_book.prebuf_since = esp_timer_get_time();
        us673_play_book_prebuffer_timer_arm();
    }
    /* 变量说明：本轮生效的预缓冲目标。 */
    int target = s_book.prebuffer_target > 0 ? s_book.prebuffer_target
                                             : DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES;
    /* 变量说明：播放环是否达到预缓冲目标。 */
    bool full = ring_used >= target;
    /* 变量说明：预缓冲是否达到最长等待时限。 */
    bool held = (esp_timer_get_time() - s_book.prebuf_since) >= CIAS_BOOK_PREBUF_MAX_HOLD_US;
    /* 变量说明：是否满足超时降级起播条件。 */
    bool degraded = held && ring_used > 0;
    /* 业务条件：未达到目标、章节未 EOF 且不满足降级条件时，继续等待。 */
    if (!full && !s_book.book_eof && !degraded)
    {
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
/**
 * 功能：处理章节未结束时播放环耗尽。
 * 参数：无。
 * 返回值：无返回值。
 */
void us673_book_on_empty(void)
{
    /* 业务条件：当前不是书流、章节已 EOF 或欠载已锁存时，不重复处理耗尽。 */
    if (!s_book.is_book || s_book.book_eof || s_book.underrun)
    {
        return;
    }
    s_book.underrun = true;
    s_book.prebuffering = true;
    s_book.prebuf_since = 0;
    /* 变量说明：本轮生效的预缓冲目标。 */
    int target = s_book.prebuffer_target > 0 ? s_book.prebuffer_target
                                             : DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES;
    joyinside_log_warn(TAG, "Audiobook underrun: empty and chapter not done, rebuffer to %dKB",
                       target / 1024);
}

/* 第一块恢复数据成功送出后清除欠载标记。 */
/**
 * 功能：清除恢复送数后的欠载状态。
 * 参数：无。
 * 返回值：无返回值。
 */
void us673_book_on_data_sent(void)
{
    /* 业务条件：当前处于欠载状态时，在恢复送数后清除欠载。 */
    if (s_book.underrun)
    {
        s_book.underrun = false;
        joyinside_log_info(TAG, "Audiobook pool recovered (underrun end)");
    }
}

/* 上游重新打开章节流时撤销旧 EOF，允许继续接收数据。 */
/**
 * 功能：处理章节流重新打开。
 * 参数：无。
 * 返回值：无返回值。
 */
void us673_book_on_stream_reopened(void)
{
    s_book.book_eof = false;
}

/* 新书流正式起播时清除上一轮欠载状态。 */
/**
 * 功能：处理新书流正式起播。
 * 参数：无。
 * 返回值：无返回值。
 */
void us673_book_on_stream_started(void)
{
    s_book.underrun = false;
}

/* 在 play_engine 中应用书流模式切换，并重置该轮流首、预缓冲和续播状态。 */
/**
 * 功能：应用书流模式并重置轮次状态。
 * 参数：is_book：是否进入书流模式。
 * 返回值：无返回值。
 */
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
    /* 业务条件：切换为书流模式时，清除新轮次的超时和开麦状态。 */
    if (is_book)
    {
        s_book.drain_timed_out = false;
        s_book.followup_mic = false;
        us673_clear_restarted();
    }
    /* 业务条件：否则退出书流模式，并清除遗留欠载状态。 */
    else
    {
        s_book.underrun = false;
    }
}

/* 在 play_engine 中标记章节 EOF，立即尝试服务残留 GET 并释放上行占用。 */
/**
 * 功能：标记章节 EOF 并释放上行占用。
 * 参数：无。
 * 返回值：无返回值。
 */
void us673_book_ctrl_all_sent(void)
{
    s_book.book_eof = true;
    us673_play_book_serve_get();
    us673_play_book_release_uplink();
}

/* 在书流有效期间应用新的预缓冲字节阈值。 */
/**
 * 功能：应用新的预缓冲阈值。
 * 参数：bytes：预缓冲字节数。
 * 返回值：无返回值。
 */
void us673_book_ctrl_set_prebuffer(uint32_t bytes)
{
    /* 业务条件：当前为书流且阈值为正时，更新预缓冲目标。 */
    if (s_book.is_book && bytes > 0)
    {
        s_book.prebuffer_target = (int)bytes;
    }
}

/* 在 play_engine 中强制结束仍占用播放器的书流，并清空本轮缓冲控制状态。 */
/**
 * 功能：强制结束书流并清理状态。
 * 参数：无。
 * 返回值：成功或无需结束为 true，失败为 false。
 */
bool us673_book_ctrl_force_end(void)
{
    /* 业务条件：书流未持有播放器通道时，不执行该控制。 */
    if (!drv_us673_book_owns_player())
    {
        return true;
    }
    /* 业务条件：播放器核心强制结束失败时，报告失败。 */
    if (!us673_play_book_force_end_core())
    {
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
/**
 * 功能：按所有者代际恢复书流。
 * 参数：owner_gen：播放器所有者代际。
 * 返回值：恢复成功为 true，否则为 false。
 */
bool us673_book_ctrl_recover(uint32_t owner_gen)
{
    /* 业务条件：当前不是书流或所有者代际不匹配时，拒绝恢复。 */
    if (!s_book.is_book || play_owner_generation() != owner_gen)
    {
        return false;
    }
    /* 业务条件：播放器核心恢复失败时，停止重建状态。 */
    if (!us673_play_book_recover_core(owner_gen))
    {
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
/**
 * 功能：置位书后回复开麦标记。
 * 参数：无。
 * 返回值：无返回值。
 */
void us673_book_ctrl_arm_followup(void)
{
    s_book.followup_mic = true;
}

/* 清除尚未消费的书后免唤醒续聊标记。 */
/**
 * 功能：清除书后免唤醒续聊标记。
 * 参数：无。
 * 返回值：无返回值。
 */
void us673_book_ctrl_clear_followup(void)
{
    s_book.followup_mic = false;
}

/* 播放器所有权复位时释放书流模式、预缓冲和后续开麦状态。 */
/**
 * 功能：播放器所有权复位时清理书流状态。
 * 参数：无。
 * 返回值：无返回值。
 */
void us673_book_on_owner_reset(void)
{
    s_book.is_book = false;
    s_book.prebuffering = false;
    s_book.prebuf_since = 0;
    s_book.underrun = false;
    s_book.followup_mic = false;
}

/* 当前播放轮次结束时清除章节 EOF 锁存。 */
/**
 * 功能：播放结束时清除章节 EOF。
 * 参数：无。
 * 返回值：无返回值。
 */
void us673_book_on_play_end(void)
{
    s_book.book_eof = false;
}

/* 新上行轮次开始时清除上一章节的 EOF 状态。 */
/**
 * 功能：上行开始时清除旧章节 EOF。
 * 参数：无。
 * 返回值：无返回值。
 */
void us673_book_on_uplink_begin(void)
{
    s_book.book_eof = false;
}

/* 上行阻塞解除时清除章节 EOF 和书后开麦标记。 */
/**
 * 功能：上行解除时清除 EOF 和开麦标记。
 * 参数：无。
 * 返回值：无返回值。
 */
void us673_book_on_uplink_clear(void)
{
    s_book.book_eof = false;
    s_book.followup_mic = false;
}

/* TTS 播放确认到达时收尾书流状态，并返回是否需要免唤醒开麦。 */
/**
 * 功能：TTS 结束时收尾书流状态。
 * 参数：cloud_done：云端回复是否完成。
 * 返回值：需要免唤醒开麦为 true，否则为 false。
 */
bool us673_book_on_tts_end(bool cloud_done)
{
    s_book.book_eof = false;
    /* 业务条件：云端完成、开麦已武装且当前已退出书流时，请求免唤醒开麦。 */
    if (cloud_done && s_book.followup_mic && !s_book.is_book)
    {
        s_book.followup_mic = false;
        return true;
    }
    return false;
}

/* 播放排空超时时锁存书流故障，并清除章节 EOF 状态。 */
/**
 * 功能：排空超时时锁存故障并清除 EOF。
 * 参数：无。
 * 返回值：无返回值。
 */
void us673_book_on_drain_timeout(void)
{
    s_book.drain_timed_out = s_book.is_book;
    s_book.book_eof = false;
}

/* OTA 接管播放器前清空全部书流生命周期和流首解析状态。 */
/**
 * 功能：OTA 接管前清空书流状态。
 * 参数：无。
 * 返回值：无返回值。
 */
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
/**
 * 功能：提示音抢占前准备书流恢复。
 * 参数：took_book：是否抢占书流通道。
 * 返回值：需要恢复为 true，否则为 false。
 */
bool us673_book_prompt_prepare(bool took_book)
{
    /* 变量说明：提示音结束后是否需要恢复书流。 */
    bool resume_book = took_book && drv_us673_book_owns_player();
    /* 业务条件：提示音确实抢占且书流仍持有播放器时，重新进入预缓冲。 */
    if (resume_book)
    {
        s_book.prebuffering = true;
        s_book.prebuf_since = 0;
        us673_play_book_prebuffer_timer_disarm();
    }
    return resume_book;
}

/* 提示音结束后对齐剩余书流数据，并恢复播放器核心状态。 */
/**
 * 功能：提示音结束后恢复书流。
 * 参数：resume_book：是否需要恢复书流。
 * 返回值：恢复成功为 true，否则为 false。
 */
bool us673_book_prompt_restore(bool resume_book)
{
    /* 业务条件：无需恢复或当前已不是书流时，拒绝提示音后恢复。 */
    if (!resume_book || !s_book.is_book)
    {
        return false;
    }
    /* 业务条件：播放环仍有书流数据时，先重新对齐帧边界。 */
    if (us673_play_book_ring_used() > 0)
    {
        book_align_prompt_resume();
    }
    us673_play_book_restore_core();
    return true;
}

/* 提示音排空后重置书流预缓冲计时起点。 */
/**
 * 功能：提示音排空后重置预缓冲计时。
 * 参数：无。
 * 返回值：无返回值。
 */
void us673_book_prompt_drained(void)
{
    /* 业务条件：提示音排空时仍在预缓冲阶段时，重置计时起点。 */
    if (s_book.prebuffering)
    {
        s_book.prebuf_since = 0;
    }
}
