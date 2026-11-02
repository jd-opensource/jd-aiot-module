#include "iot_xmodem_ota.h"

#include <string.h>
#include <strings.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"

#include "joyinside_log.h"

#include "app_event.h"
#include "app_mem.h"
#include "app_task.h"
#include "app_task_prio.h"
#include "svc_dev_info.h"
#include "at_uart_service.h"
#include "drv_at_uart.h"
#include "xmodem.h"                    /* joyinside_calculate_file_crc32 声明 */
#include "xmodem_transmitter.h"        /* 流式块源返回状态 */
#include "http_util.h"                 /* 流式下载 */
#include "mbedtls/md5.h"
#include "at_cmd_ids.h"

#include "iot_service.h"
#include "iot_ota.h"                   /* xiot_ota_param_t、iot_ota_state_report、OTA_STATE_* */
#include "iot_spec.h"                  /* iot_spec_arm_notify_all 声明 */
#include "joyinside_ota.h"             /* OTA_STATE_* 状态码 */

/* ======================= iot_xmodem_ota 框架卡 ======================
 * 职责：经 AT UART 的 XMODEM 把外部主机 MCU 固件送出去——小固件先落 /mcu 再发，
 *       大固件边下载边透传。
 *
 *   来源（入口 4）          关键链路（本文件）                         去向（出口 4）
 * ① iot_msg 启动本地 ─► start_at_protocol ─► 打包 WRITE_OTA_START ─► 主机
 * ② iot_msg 启动流式 ─► stream_start ─► 建会话 ─► 下载任务 ─► 环形缓冲
 * ③ 主机请求镜像 ─► on_read_ota_start ─┬─[有流式会话]─► prepare_stream ─► 块源 stream_get_block
 *                                      └─[无流式会话]─► 本地文件 prepare
 * ④ 应答/完成回调 ─► write_ota_start_rsp / on_xmodem_done ─────────► 云端（OTA 状态事件）
 *
 * [有流式会话] s_stream 非空且未中止
 * 时序：受理 ─► WRITE_OTA_START ─[主机接受]─► 主机请求 READ ─► XMODEM 送镜像 ─► 上报结果
 * 文件职责：本文件管 MCU 侧会话与分片 | 拉文件在 iot_resource.c | AT 收发在 drv_at_uart
 * =================================================================== */

#define READ_OTA_START_SUCCESS         0x01
#define READ_OTA_START_FAIL            0x00

#define WRITE_OTA_START_RSP_TIMEOUT_MS 400

/* 按 AT 命令集线协议的大端序打包。 */
#define PUT_U32_BE(buf, off, val)                          \
    do {                                                   \
        (buf)[(off)++] = (uint8_t)(((val) >> 24) & 0xFF);  \
        (buf)[(off)++] = (uint8_t)(((val) >> 16) & 0xFF);  \
        (buf)[(off)++] = (uint8_t)(((val) >> 8) & 0xFF);   \
        (buf)[(off)++] = (uint8_t)((val) & 0xFF);          \
    } while (0)

/* 日志标签，用于标识本模块输出。 */
static const char *TAG = "iot_xmodem_ota";

/* 覆盖整个 MCU OTA 过程，防止重复 OTA 或删除文件。
 * 本地或流式 OTA 调度任务置位；握手回调、RX 任务中的传输结束回调或流式下载任务
 * 异常退出时清除。任务清理前须确认仍持有 s_stream，避免误清后续会话。
 */
static volatile bool s_running;

/* 查询是否存在活跃流式会话。 */
static bool stream_is_active(void);

/**
 * @brief 发布 MCU OTA 结束事件。
 * @return 无返回值。
 */
static void mcu_ota_end(void)
{
    /* 发布 MCU OTA 结束事件。 */
    app_event_post(APP_EVT_MCU_OTA_END);
}

/**
 * @brief 查询本地或流式 MCU OTA 是否正在运行。
 * @return true 表示存在 OTA 流程，false 表示当前空闲。
 */
bool iot_xmodem_ota_is_running(void)
{
    /* 返回本地或流式 MCU OTA 状态。 */
    return s_running || stream_is_active();
}

/* ── 升级透传（流式） ──────────────────────────────────────────────────────
 * 大于 1M 的固件无法暂存于 /mcu 分区，因此下载和 XMODEM 推送并行：下载任务
 * 将 HTTP 数据块写入 PSRAM 环形缓冲，UART1 RX 任务中的 XMODEM 发送器在外部主机
 * ACK 后从环形缓冲取块。采用 XMODEM-1K（1024 字节块）以提高大镜像发送速度。
 *
 * 过程：mcu_stream 调度任务在 stream_start 中创建上下文并发布至 s_stream；下载任务
 * 持有并在退出时释放。握手拒绝、传输结束、下载失败或主机未请求时均通过设置
 * ctx->abort 触发清理，下载任务会在轮询或接收时限内发现并释放。s_stream_lock
 * 串行化会话发布、撤销及 RX 任务握手期间的上下文访问。
 */

/* 环形缓冲较大：下载远快于 115200 推送，缓冲即下载超前量，也是 TCP 空闲期的间隔。
 * 512KB 约 45 秒推送余量，给下载失败重连或续传留窗口。
 */
#define STREAM_RING_SIZE         (512 * 1024)  /* 下载与 UART 间的 PSRAM 环形缓冲 */
#define STREAM_RING_SIZE_FALLBACK (64 * 1024)  /* 内存不足时降级 */
#define STREAM_BLOCK_SIZE        1024          /* 大于 1M 固件使用 XMODEM-1K 块 */
#define STREAM_PUSH_TIMEOUT_MS   30000         /* 生产端：环满持续该时长则中止 */
#define STREAM_NO_REQUEST_MS     30000         /* 下载完成后主机超时未请求则中止 */
#define STREAM_DL_MAX_RETRY      8             /* 下载失败重试次数 (断点续传) */
#define STREAM_DL_RETRY_DELAY_MS 1000          /* 重试间隔 */
/* 等主机请求镜像期间的轮询间隔，单位毫秒。 */
#define STREAM_WAIT_POLL_MS               200
/* MD5 摘要 16 字节，转成十六进制含结尾共 33 字节。 */
#define MD5_DIGEST_BYTES                  16
#define MD5_HEX_MAX_LEN                   33
/* CRC32 的初值和最终异或值。 */
#define CRC32_INIT_VALUE                  0xFFFFFFFFU
#define CRC32_FINAL_XOR                   0xFFFFFFFFU
/* OTA 协议载荷缓冲长度，单位字节。 */
#define OTA_PAYLOAD_MAX_LEN               128

typedef struct
{
    xiot_ota_param_t params;       /* OTA 动作参数快照（url/ver/md5/size） */
    uint8_t         *ring;         /* PSRAM 环形缓冲 */
    size_t           ring_size;    /* 环形缓冲容量，单位为字节。 */
    size_t           head;         /* 生产端索引 */
    size_t           tail;         /* 消费端索引 */
    size_t           count;        /* 环形缓冲内字节数 */
    size_t           delivered;    /* 已交给 XMODEM 发送器的字节数，仅 RX 任务访问 */
    SemaphoreHandle_t lock;        /* 保护环形缓冲索引和计数 */
    SemaphoreHandle_t space_sem;   /* 消费端通知生产端空间已释放 */
    volatile bool     download_done; /* 下载任务是否已结束。 */
    volatile bool     download_ok;   /* 下载任务是否成功完成。 */
    volatile bool     abort;       /* 请求清理，由下载任务释放上下文 */
    volatile bool     transfer_started;  /* 已响应并提交 READ_OTA_START */
    uint32_t          dl_range_start;   /* 本次下载请求的起始偏移 (0=全量, >0=Range 续传) */
    uint32_t          skip;        /* 全量重下时丢弃的前缀字节数 (= 已推送 delivered) */
    bool              range_unsupported; /* 服务器已明确忽略 Range */
    uint32_t          crc;         /* 运行中 CRC32，初值 0xFFFFFFFF，最终异或 0xFFFFFFFF */
    /* 最近一块的副本: XMODEM 主机 NACK / ACK 超时会重试同一块 (再次 get_block 同偏移)。
       环形缓冲是流式的, 已 pop 的数据无法重取, 所以必须缓存副本供重试, 否则重试时
       数据错位 -> CRC 必错 -> 5 次重试后 CAN 中止, 一次噪声就整场升级失败。 */
    uint8_t           last_block[STREAM_BLOCK_SIZE];
    uint32_t          last_block_offset;   /* 0xFFFFFFFF = 无副本 */
    bool              last_block_valid; /* 最近块副本是否可用于重发。 */
    mbedtls_md5_context md5_ctx; /* 流式下载的 MD5 上下文。 */
    bool              md5_init;  /* MD5 上下文是否已初始化。 */
}
mcu_stream_ctx_t;

/* 活跃流式会话；无会话时为 NULL，由 s_stream_lock 保护。 */
static SemaphoreHandle_t s_stream_lock; /* 串行化流式会话的发布与访问。 */
static mcu_stream_ctx_t *s_stream;       /* 当前发布的流式会话。 */

/* 流式下载任务在文件末尾定义，这里先声明给下面的任务描述引用。 */
static void stream_download_task(void *arg);
/* 按 AT 集线协议打包镜像描述段（大小/版本/CRC32/MD5）。 */
static uint16_t ota_put_image_desc(uint8_t *buf, uint16_t off, const xiot_ota_param_t *param,
                                   uint32_t crc32);

/* 任务目录：一次升级起一个下载任务，任务做完自删。 */
static const app_task_spec_t k_stream_task_spec =
{
    .name = "mcu_stream",
    .fn = stream_download_task,
    .stack_bytes = APP_TASK_STACK_OTA,
    .priority = APP_TASK_PRIO_OTA,
    .core_id = APP_TASK_CORE_ANY,
    .caps = 0,
};

/**
 * @brief 请求取消当前流式会话并唤醒阻塞任务。
 * @return 无返回值。
 */
static void stream_cancel(void)
{
    /* 标记流式会话中止并唤醒阻塞任务。 */
    mcu_stream_ctx_t *c; /* 当前活跃的流式会话。 */
    xSemaphoreTake(s_stream_lock, portMAX_DELAY);
    c = s_stream;
    /* 存在活跃会话时，标记中止并唤醒其等待任务。 */
    if (c)
    {
        c->abort = true;
        /* 唤醒可能正在等待环形缓冲空间的下载任务。 */
        xSemaphoreGive(c->space_sem);
    }
    xSemaphoreGive(s_stream_lock);
}

/* 加锁检查是否已发布流式会话。 */
/**
 * @brief 加锁查询是否存在已发布的流式会话。
 * @return true 表示会话存在，false 表示无会话。
 */
static bool stream_is_active(void)
{
    /* 加锁读取流式会话是否存在。 */
    bool active; /* 是否存在已发布的流式会话。 */
    xSemaphoreTake(s_stream_lock, portMAX_DELAY);
    active = (s_stream != NULL);
    xSemaphoreGive(s_stream_lock);
    return active;
}

/* ── 环形缓冲 ───────────────────────────────────────────────────────────── */

/**
 * @brief 将下载数据写入流式环形缓冲，空间不足时等待。
 * @param[in,out] c 流式会话上下文。
 * @param[in] data 待写入的数据。
 * @param[in] len 待写入字节数。
 * @return 0 表示写入成功，-1 表示会话中止或等待超时。
 */
static int stream_ring_push(mcu_stream_ctx_t *c, const uint8_t *data, size_t len)
{
    /* 等待足够空间或中止、超时。 */
    /* 环满等待截止时刻。 */
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(STREAM_PUSH_TIMEOUT_MS);
    for (;;)
    {
        /* 会话已被请求中止时，停止当前等待或清理流程。 */
        if (c->abort)
        {
            return -1;
        }
        xSemaphoreTake(c->lock, portMAX_DELAY);
        size_t space = c->ring_size - c->count; /* 当前可写空间。 */
        xSemaphoreGive(c->lock);
        /* 剩余空间可容纳整段数据时，结束等待并开始写入。 */
        if (space >= len)
        {
            break;
        }
        /* 等待超过环形缓冲写入期限时，按传输停滞返回失败。 */
        if (xTaskGetTickCount() > deadline)
        {
            joyinside_log_err(TAG, "stream: ring full timeout (transfer stalled?)");
            return -1;
        }
        xSemaphoreTake(c->space_sem, pdMS_TO_TICKS(50));
    }
    /* 加锁写入环形缓冲。 */
    xSemaphoreTake(c->lock, portMAX_DELAY);
    /* i 为当前写入字节在输入数据中的索引。 */
    for (size_t i = 0; i < len; i++)
    {
        c->ring[c->head] = data[i];
        c->head = (c->head + 1) % c->ring_size;
    }
    c->count += len;
    xSemaphoreGive(c->lock);
    return 0;
}

/**
 * @brief 清空重试前的环形缓冲，避免旧数据与续传数据重复。
 * @param[in,out] c 流式会话上下文。
 * @return 无返回值。
 */
static void stream_ring_reset(mcu_stream_ctx_t *c)
{
    /* 清空重试前的旧下载数据。 */
    xSemaphoreTake(c->lock, portMAX_DELAY);
    c->head = 0;
    c->tail = 0;
    c->count = 0;
    xSemaphoreGive(c->lock);
}

/* 缓存刚发出的整块，供主机 NACK 或 ACK 超时时重发。 */
static void stream_cache_last_block(mcu_stream_ctx_t *c, uint32_t offset, const uint8_t *buffer,
                                    size_t len)
{
    c->last_block_offset = offset;
    c->last_block_valid = true;
    memcpy(c->last_block, buffer, len);
}

/* 锁内把一块数据取进 buffer；数据没到返回 false，need_out 是实际有效字节数。 */
static bool stream_take_locked(mcu_stream_ctx_t *c, uint8_t *buffer, size_t len, size_t *need_out)
{
    /* remaining 是尚未交付的镜像字节数，need 是本次实际消费的有效字节数。 */
    size_t remaining = c->params.fireware_size - c->delivered;
    size_t need = (len < remaining) ? len : remaining;
    /* final_block 表示这次请求覆盖镜像末块；have 表示数据够，且末块已确认下载结束。 */
    bool final_block = remaining <= len;
    bool have = (c->count >= need) && (!final_block || c->download_done);
    /* i 是当前取出的字节在输出块中的下标。 */
    size_t i = 0;

    /* 前置条件：数据还不够，让发送器稍后重试。 */
    if (!have)
    {
        return false;
    }
    for (i = 0; i < need; i++)
    {
        buffer[i] = c->ring[c->tail];
        c->tail = (c->tail + 1) % c->ring_size;
    }
    c->count -= need;
    c->delivered += need;
    *need_out = need;
    return true;
}

/* 主机重试同一块时复用上一块副本；不是重试返回 false。调用方已持锁。 */
static bool stream_reuse_last_block(mcu_stream_ctx_t *c, uint32_t offset, uint8_t *buffer,
                                    size_t len)
{
    /* 前置条件：没有副本，或请求的偏移不是上一块。 */
    if (!c->last_block_valid || offset != c->last_block_offset)
    {
        return false;
    }
    memcpy(buffer, c->last_block, len);
    return true;
}

/* 从环形缓冲取一块交给发送器：出错、缺数据、就绪三种结果。 */
static int stream_serve_block(mcu_stream_ctx_t *c, uint32_t offset, uint8_t *buffer, size_t len)
{
    /* need 是本次实际取出的有效字节数。 */
    size_t need = 0;

    xSemaphoreTake(c->lock, portMAX_DELAY);

    /* 前置条件：会话已中止，或下载已结束且失败。 */
    if (c->abort || (c->download_done && !c->download_ok))
    {
        xSemaphoreGive(c->lock);
        joyinside_log_err(TAG, "stream: source failed");
        return XMODEM_BLOCK_ERROR;
    }
    /* 第 1 步：主机重试同一块时直接复用副本。 */
    if (stream_reuse_last_block(c, offset, buffer, len))
    {
        xSemaphoreGive(c->lock);
        return XMODEM_BLOCK_READY;
    }
    /* 第 2 步：数据够就取出去，不够就让发送器稍后重试。 */
    if (!stream_take_locked(c, buffer, len, &need))
    {
        xSemaphoreGive(c->lock);
        return XMODEM_BLOCK_PENDING;
    }
    xSemaphoreGive(c->lock);
    xSemaphoreGive(c->space_sem);

    /* 末块有效数据不足请求长度时，按 XMODEM 要求补 CTRL-Z。 */
    if (need < len)
    {
        memset(buffer + need, CTRL_Z, len - need);
    }
    /* 缓存本块，供 NACK 或超时重试。 */
    stream_cache_last_block(c, offset, buffer, len);
    return XMODEM_BLOCK_READY;
}

/**
 * @brief 向 XMODEM 发送器提供指定偏移的数据块。
 * @param[in] offset 请求块在镜像中的偏移。
 * @param[out] buffer 接收块数据的缓冲区。
 * @param[in] len 请求块长度。
 * @param[in] ctx 流式会话上下文。
 * @return XMODEM_BLOCK_READY 表示数据就绪，PENDING 表示暂缺数据，ERROR 表示源失败。
 */
static int stream_get_block(uint32_t offset, uint8_t *buffer, size_t len, void *ctx)
{
    /* c 是块源所属的流式会话。 */
    mcu_stream_ctx_t *c = (mcu_stream_ctx_t *)ctx;

    /* 前置条件：上下文为空，或会话已中止。 */
    if (!c || c->abort)
    {
        return XMODEM_BLOCK_ERROR;
    }
    /* 前置条件：请求长度超过流式块上限。 */
    if (len > STREAM_BLOCK_SIZE)
    {
        joyinside_log_err(TAG, "stream: get_block len %u > %u", (unsigned)len,
                          (unsigned)STREAM_BLOCK_SIZE);
        return XMODEM_BLOCK_ERROR;
    }

    /* 取出这一块交给发送器。 */
    return stream_serve_block(c, offset, buffer, len);
}

/* ── 下载任务（持有并释放上下文） ────────────────────────────────────────── */

/* 核对响应长度：等于完整镜像或剩余镜像才算正常，否则返回 -1。 */
static int stream_recv_check_length(mcu_stream_ctx_t *c, int content_length)
{
    /* 第 1 种：响应就是整个镜像。 */
    if ((uint32_t)content_length == c->params.fireware_size)
    {
        /* 请求了续传却收到整个镜像，说明服务端忽略了 Range。 */
        if (c->dl_range_start > 0)
        {
            joyinside_log_warn(TAG, "stream: server ignores Range, full re-download, skip %u",
                               (unsigned)c->delivered);
            c->range_unsupported = true;
            c->skip = (uint32_t)c->delivered;
        }
        return 0;
    }
    /* 第 2 种：响应正好是剩下那一段。 */
    if ((uint32_t)content_length == c->params.fireware_size - c->dl_range_start)
    {
        return 0;
    }
    joyinside_log_err(TAG, "stream: size mismatch: expect %u, got %d",
                      (unsigned)(c->params.fireware_size - c->dl_range_start), content_length);
    return -1;
}

/* 全量重下时砍掉已推送过的前缀；整段都在前缀里返回 1，调用方直接结束。 */
static int stream_recv_drop_pushed(mcu_stream_ctx_t *c, unsigned char **buf, int *len, int *offset)
{
    /* drop 是这一段要丢掉的前缀长度。 */
    int drop = 0;

    /* 前置条件：这次不是全量重下，不用丢前缀。 */
    if (c->skip == 0)
    {
        return 0;
    }
    /* 整段都落在已推送前缀里，什么都不剩。 */
    if (*offset + *len <= (int)c->skip)
    {
        return 1;
    }
    /* 跨过跳过边界时只保留边界后的部分。 */
    if (*offset < (int)c->skip)
    {
        drop = (int)c->skip - *offset;
        *buf += drop;
        *len -= drop;
        *offset += drop;
    }
    return 0;
}

/* 先累计 CRC 和 MD5，再把数据写进环形缓冲。 */
static int stream_recv_push(mcu_stream_ctx_t *c, const unsigned char *buf, int len)
{
    c->crc = joyinside_calculate_crc32(c->crc, buf, (uint32_t)len);

    /* MD5 已启用时一起累计。 */
    if (c->md5_init)
    {
        mbedtls_md5_update(&c->md5_ctx, buf, (size_t)len);
    }
    /* 前置条件：环形缓冲写不进去，这次接收按失败处理。 */
    if (stream_ring_push(c, buf, (size_t)len) != 0)
    {
        return -1;
    }
    return 0;
}

/* 下载完成或跨过新的 10% 档位时打一条进度日志。 */
static void stream_recv_log_progress(mcu_stream_ctx_t *c, int offset, int len)
{
    /* downloaded 是这一段处理完后的下载字节数，progress/previous 是前后的百分比。 */
    uint32_t downloaded = (uint32_t)(offset + len);
    uint32_t progress = (uint32_t)((uint64_t)downloaded * 100 / c->params.fireware_size);
    uint32_t previous = (uint32_t)((uint64_t)offset * 100 / c->params.fireware_size);

    if (progress == 100 || progress / 10 != previous / 10)
    {
        joyinside_log_info(TAG, "stream: download progress %u%% (%u/%u bytes)",
                           progress, downloaded, (unsigned)c->params.fireware_size);
    }
}

/**
 * @brief 接收 HTTP 下载数据并写入流式环形缓冲。
 * @param[in] param 流式会话上下文。
 * @param[in,out] buf 本次下载数据；跳过已推送前缀时会移动起始位置。
 * @param[in] len 本次数据长度。
 * @param[in] offset 本次数据在 HTTP 响应中的偏移。
 * @param[in] content_length HTTP 响应内容总长度。
 * @return 0 表示处理成功，-1 表示参数、长度或缓冲写入失败。
 */
static int stream_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    /* c 是本次 HTTP 下载所属的流式会话。 */
    mcu_stream_ctx_t *c = (mcu_stream_ctx_t *)param;

    /* 前置条件：上下文为空或会话已中止。 */
    if (!c || c->abort)
    {
        return -1;
    }
    /* 前置条件：响应长度既不是完整镜像也不是剩余镜像。 */
    if (stream_recv_check_length(c, content_length) != 0)
    {
        return -1;
    }

    /* 第 1 步：全量重下时砍掉已推送的前缀；整段都丢就直接结束。 */
    if (stream_recv_drop_pushed(c, &buf, &len, &offset) != 0)
    {
        return 0;
    }
    /* 前置条件：这段数据越过了声明的镜像大小。 */
    if ((uint32_t)(offset + len) > c->params.fireware_size)
    {
        joyinside_log_err(TAG, "stream: overrun offset=%d len=%d size=%u",
                          offset, len, (unsigned)c->params.fireware_size);
        return -1;
    }

    /* 第 2 步：算 CRC、累计 MD5、写进环形缓冲。 */
    if (stream_recv_push(c, buf, len) != 0)
    {
        return -1;
    }

    /* 第 3 步：按进度打日志。 */
    stream_recv_log_progress(c, offset, len);
    return 0;
}

/* 首次全量下载：重开 MD5 上下文并把 CRC 复位。 */
static void stream_verify_reset(mcu_stream_ctx_t *c)
{
    /* 上一轮留下的 MD5 上下文先释放。 */
    if (c->md5_init)
    {
        mbedtls_md5_free(&c->md5_ctx);
    }
    c->md5_init = false;

    /* 云端给了 32 位 MD5 才在下载过程中校验完整镜像。 */
    if (strlen(c->params.md5) == 32)
    {
        mbedtls_md5_init(&c->md5_ctx);
        mbedtls_md5_starts(&c->md5_ctx);
        c->md5_init = true;
    }
    c->crc = CRC32_INIT_VALUE;
}

/* 非首次全量重下：跳过已推送前缀后覆盖不到完整镜像，停用全量校验。 */
static void stream_verify_drop(mcu_stream_ctx_t *c)
{
    if (c->md5_init)
    {
        mbedtls_md5_free(&c->md5_ctx);
        c->md5_init = false;
    }
}

/* 准备本轮下载：定起始偏移和前缀跳过策略，以及对应的校验状态。 */
static void stream_prepare_attempt(mcu_stream_ctx_t *c, int attempt, bool full)
{
    /* 前置条件：本轮走断点续传，从已交付位置接着下，不再做全量校验。 */
    if (!full)
    {
        c->dl_range_start = (uint32_t)c->delivered;
        c->skip = 0;
        c->md5_init = false;
        return;
    }

    c->dl_range_start = 0;
    /* 首次全量从零开始；重下时把已经推送过的前缀跳过。 */
    c->skip = (attempt == 0) ? 0 : (uint32_t)c->delivered;

    if (attempt == 0)
    {
        stream_verify_reset(c);
    }
    else
    {
        stream_verify_drop(c);
    }
}

/* 处理一次下载失败：决定下一轮全量重下还是续传，并打一条告警。 */
static bool stream_retry_full(mcu_stream_ctx_t *c, int ret, int attempt)
{
    /* 下载器明确报告不支持 Range 时，后面只能全量重下。 */
    if (ret == HTTP_UTIL_ERR_RANGE_UNSUPPORTED)
    {
        c->range_unsupported = true;
    }
    /* full 表示下一轮是否全量重下：服务端不支持 Range 或还没推送过数据时只能全量。 */
    bool full = c->range_unsupported || c->delivered == 0;

    joyinside_log_warn(TAG, "stream: download failed (attempt %d): %s, retry in %dms", attempt,
                       full ? "server has no Range support" : "will resume from offset",
                       STREAM_DL_RETRY_DELAY_MS);
    return full;
}

/* 下载成功且校验启用时比对最终 MD5；不一致把结果改成失败，最后释放上下文。 */
static int stream_download_verify_md5(mcu_stream_ctx_t *c, int ret)
{
    /* digest 是下载内容的二进制 MD5 摘要。 */
    unsigned char digest[MD5_DIGEST_BYTES];
    /* md5_str 是下载内容的十六进制 MD5 字符串。 */
    char md5_str[MD5_HEX_MAX_LEN] = { 0 };
    /* hex 是摘要半字节到小写十六进制字符的映射表。 */
    static const char hex[] = "0123456789abcdef";

    /* 前置条件：这次没启用 MD5 校验，或下载本身就没成功。 */
    if (!c->md5_init || ret != 0)
    {
        /* 启用了就顺手释放，别把上下文漏掉。 */
        if (c->md5_init)
        {
            mbedtls_md5_free(&c->md5_ctx);
        }
        return ret;
    }
    mbedtls_md5_finish(&c->md5_ctx, digest);

    /* i 是摘要字节下标，逐字节写成两位十六进制。 */
    for (int i = 0; i < MD5_DIGEST_BYTES; i++)
    {
        md5_str[i * 2] = hex[(digest[i] >> 4) & 0x0F];
        md5_str[i * 2 + 1] = hex[digest[i] & 0x0F];
    }
    /* 前置条件：算出来的摘要和云端给的预期不一致。 */
    if (strcasecmp(c->params.md5, md5_str) != 0)
    {
        joyinside_log_err(TAG, "stream: MD5 mismatch: expect(%s) actual(%s)",
                          c->params.md5, md5_str);
        ret = -1;
    }
    mbedtls_md5_free(&c->md5_ctx);
    return ret;
}

/* 下载镜像：失败按服务端能力续传或全量重下，最多 STREAM_DL_MAX_RETRY 次。 */
static int stream_download_run(mcu_stream_ctx_t *c)
{
    /* ret 是最近一次下载结果，full 表示这一轮是不是全量重下。 */
    int ret = -1;
    bool full = true;

    /* attempt 是当前尝试序号；会话被中止后不再重试。 */
    for (int attempt = 0; attempt <= STREAM_DL_MAX_RETRY && !c->abort; attempt++)
    {
        /* 前置条件：不是第一轮，先把上一轮的残留清掉。 */
        if (attempt > 0)
        {
            stream_ring_reset(c);
        }

        /* 第 1 步：定本轮起始偏移和校验状态。 */
        stream_prepare_attempt(c, attempt, full);

        joyinside_log_info(TAG, "stream: download attempt %d, offset=%u%s", attempt,
                           (unsigned)c->dl_range_start,
                           (full && attempt > 0) ? " (full re-download, skip pushed)" : "");

        /* 第 2 步：真正下载这一段。 */
        ret = http_util_download(c->params.url, c->dl_range_start, stream_recv_cb, c);

        /* 前置条件：下载成功或会话已被中止，不用再试。 */
        if (ret == 0 || c->abort)
        {
            break;
        }

        /* 第 3 步：失败就定下一轮全量还是续传，等一会儿再试。 */
        full = stream_retry_full(c, ret, attempt);
        vTaskDelay(pdMS_TO_TICKS(STREAM_DL_RETRY_DELAY_MS));
    }

    /* 收尾：比对最终 MD5。 */
    return stream_download_verify_md5(c, ret);
}

/* 把下载结果写进上下文，块源据此判断还能不能继续供数。 */
static void stream_download_publish(mcu_stream_ctx_t *c, int ret)
{
    xSemaphoreTake(c->lock, portMAX_DELAY);
    c->download_ok = (ret == 0);
    c->download_done = true;
    xSemaphoreGive(c->lock);

    joyinside_log_info(TAG, "stream: download %s (%u bytes, crc32=0x%08X)",
                       c->download_ok ? "done" : "failed", (unsigned)c->params.fireware_size,
                       (unsigned)(c->crc ^ CRC32_FINAL_XOR));
}

/* 下载侧失败的统一收尾：上报、清运行标记、发结束事件，并标记会话中止。 */
static void stream_abort_download_failed(mcu_stream_ctx_t *c)
{
    iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_DOWNLOAD_FAILED, 0);
    s_running = false;
    mcu_ota_end();
    c->abort = true;
}

/* 下载失败或主机一直不请求时上报并中止会话；需要中止返回 true。 */
static bool stream_wait_check_failed(mcu_stream_ctx_t *c, TickType_t no_req_deadline)
{
    /* 前置条件：下载已经结束而且失败了，不用再等主机请求。 */
    if (c->download_done && !c->download_ok)
    {
        joyinside_log_err(TAG, "stream: download failed before the host requested");
        stream_abort_download_failed(c);
        return true;
    }
    /* 前置条件：下载完成了，但主机一直没来请求，过了截止时刻就放弃。 */
    if (c->download_done && xTaskGetTickCount() > no_req_deadline)
    {
        joyinside_log_warn(TAG, "stream: host never requested the image, aborting");
        stream_abort_download_failed(c);
        return true;
    }
    return false;
}

/* 等主机来请求镜像；会话被中止或判定失败就返回，交给收尾。 */
static void stream_wait_host_request(mcu_stream_ctx_t *c)
{
    /* no_req_deadline 是等主机请求的截止时刻，最多 STREAM_NO_REQUEST_MS。 */
    TickType_t no_req_deadline = xTaskGetTickCount() + pdMS_TO_TICKS(STREAM_NO_REQUEST_MS);

    for (;;)
    {
        /* 前置条件：别的路径已经请求清理本会话。 */
        if (c->abort)
        {
            return;
        }
        /* 主机还没请求时，检查下载失败和等待超时。 */
        if (!c->transfer_started && stream_wait_check_failed(c, no_req_deadline))
        {
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(STREAM_WAIT_POLL_MS));
    }
}

/* 撤销会话发布并释放它持有的全部资源，最后删掉本任务。 */
static void stream_session_release(mcu_stream_ctx_t *c)
{
    xSemaphoreTake(s_stream_lock, portMAX_DELAY);

    /* 全局会话仍指向本上下文时才撤销，避免误清后续会话。 */
    if (s_stream == c)
    {
        s_running = false;
        s_stream = NULL;
    }
    xSemaphoreGive(s_stream_lock);

    vSemaphoreDelete(c->lock);
    vSemaphoreDelete(c->space_sem);
    app_mem_free(c->ring);
    app_mem_free(c);
    joyinside_log_info(TAG, "stream: session cleaned up");
    vTaskDelete(NULL);
}

/**
 * @brief 下载流式固件、执行校验并负责会话资源清理。
 * @param[in] arg 流式会话上下文。
 * @return 无返回值；任务结束时自删。
 */
static void stream_download_task(void *arg)
{
    /* c 是下载任务持有、退出时释放的流式会话。 */
    mcu_stream_ctx_t *c = (mcu_stream_ctx_t *)arg;
    /* ret 是最终下载结果，0 表示成功。 */
    int ret = -1;

    /* 第 1 步：下载镜像并做最终 MD5 校验。 */
    ret = stream_download_run(c);

    /* 第 2 步：把结果写进上下文，块源据此决定还能不能供数。 */
    stream_download_publish(c, ret);

    /* 第 3 步：等主机请求镜像；下载失败或一直不来就上报并中止。 */
    stream_wait_host_request(c);

    /* 收尾：撤销会话、释放资源、删除本任务。 */
    stream_session_release(c);
}

/* ── 本机向主机通知 MCU 固件可用（WRITE_OTA_START） ─────────────────────── */

/* 应答没有"已接受"时的统一收尾：清运行标记、上报失败并让流式会话退出。 */
static void write_ota_start_fail(void)
{
    s_running = false;
    mcu_ota_end();

    /* 还有流式会话时，同步上报失败并请求取消。 */
    if (stream_is_active())
    {
        iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_UPDATE_FAILED, 0);
        stream_cancel();
    }
}

/**
 * @brief 处理 WRITE_OTA_START 应答并在失败时收敛会话。
 * @param[in] payload 应答载荷；NULL 表示应答超时。
 * @param[in] len 应答载荷长度，本回调不使用。
 * @param[in] user_data 待释放的 MCU OTA 参数。
 * @return 无返回值。
 */
static void write_ota_start_rsp(const uint8_t *payload, uint16_t len, void *user_data)
{
    (void)len;

    /* 前置条件：空载荷表示主机应答超时。 */
    if (payload == NULL)
    {
        joyinside_log_warn(TAG, "WRITE_OTA_START: host ack timeout");
        write_ota_start_fail();
    }
    /* 前置条件：应答成功，保持运行标记等主机来请求镜像。 */
    else if (payload[0] == 0)
    {
        joyinside_log_info(TAG, "WRITE_OTA_START: host accepted");
    }
    /* 其余应答值按主机忙处理。 */
    else
    {
        joyinside_log_warn(TAG, "WRITE_OTA_START: host busy (0x%02X)", payload[0]);
        write_ota_start_fail();
    }
    app_mem_free(user_data);
}

/**
 * @brief 启动本地 MCU 镜像的 XMODEM 升级通知流程。
 * @param[in] user_data MCU OTA 参数，通知入队成功后由应答回调释放。
 * @return 0 表示通知已入队，-1 表示参数无效、资源冲突或入队失败。
 */
int iot_xmodem_ota_start_at_protocol(void *user_data)
{
    /* param 是本轮 MCU OTA 参数，入队成功后由应答回调释放。 */
    xiot_ota_param_t *param = (xiot_ota_param_t *)user_data;
    /* payload 是 WRITE_OTA_START 载荷，off 是它的长度。 */
    uint8_t payload[OTA_PAYLOAD_MAX_LEN] = { 0 };
    uint16_t off = 0;

    /* 前置条件：声学测试正占着升级链路。 */
    if (iot_service_audio_test_active())
    {
        return -1;
    }
    /* 前置条件：调用参数为空。 */
    if (user_data == NULL)
    {
        joyinside_log_err(TAG, "start_at_protocol: NULL param");
        return -1;
    }

    /* 第 1 步：本地镜像的 CRC 已知，直接按协议打包通知载荷。 */
    off = ota_put_image_desc(payload, 0, param, param->crc32);

    /* 第 2 步：标记运行并异步发通知；入队失败只清标记，参数仍归调用方。 */
    s_running = true;

    if (!drv_at_uart_send(AT_CMD_WRITE_OTA_START, AT_CMD_WRITE_OTA_START_RSP,
                          payload, off, WRITE_OTA_START_RSP_TIMEOUT_MS,
                          write_ota_start_rsp, param))
    {
        joyinside_log_err(TAG, "WRITE_OTA_START enqueue failed");
        s_running = false;
        return -1;
    }
    return 0;
}

/* ── 升级透传：启动流式会话 ─────────────────────────────────────────────── */

/**
 * @brief 释放还没有交给下载任务的流式上下文资源。
 * @param[in] c 待释放的流式会话上下文。
 * @return 无返回值。
 */
static void stream_ctx_free(mcu_stream_ctx_t *c)
{
    /* 释放未发布流式上下文的全部资源。 */
    /* 上下文为空时，无资源需要释放或分配失败需返回。 */
    if (!c)
    {
        return;
    }
    /* 互斥锁已创建时，释放该同步资源。 */
    if (c->lock)
    {
        vSemaphoreDelete(c->lock);
    }
    /* 空间信号量已创建时，释放该同步资源。 */
    if (c->space_sem)
    {
        vSemaphoreDelete(c->space_sem);
    }
    /* 环形缓冲已分配时，释放其内存。 */
    if (c->ring)
    {
        app_mem_free(c->ring);
    }
    app_mem_free(c);
}

/* 检查流式入口的启动条件；不允许时打完日志返回 false。 */
static bool is_stream_start_allowed(xiot_ota_param_t *param)
{
    /* 前置条件：声学测试正占着升级链路。 */
    if (iot_service_audio_test_active())
    {
        return false;
    }
    /* 前置条件：调用参数为空。 */
    if (param == NULL)
    {
        joyinside_log_err(TAG, "stream_start: NULL param");
        return false;
    }
    /* 前置条件：固件能放进本地分区，不该走流式入口。 */
    if (param->fireware_size <= MCU_FW_LOCAL_MAX_SIZE)
    {
        joyinside_log_err(TAG, "stream_start: size %u fits locally, use start_at_protocol",
                          (unsigned)param->fireware_size);
        return false;
    }
    /* 前置条件：流式会话锁还没建起来。 */
    if (!s_stream_lock)
    {
        joyinside_log_err(TAG, "stream_start: not initialised");
        return false;
    }
    return true;
}

/* 从 off 开始依次写：镜像大小、版本长度和版本、CRC32、MD5，返回新的偏移。 */
static uint16_t ota_put_image_desc(uint8_t *buf, uint16_t off, const xiot_ota_param_t *param,
                                   uint32_t crc32)
{
    /* ver_len 是版本字符串的有效长度，最长 IOT_OTA_VERSION_MAX_LEN。 */
    uint8_t ver_len = 0;

    PUT_U32_BE(buf, off, param->fireware_size);
    ver_len = (uint8_t)strnlen(param->version, IOT_OTA_VERSION_MAX_LEN);
    buf[off++] = ver_len;
    memcpy(&buf[off], param->version, ver_len);
    off += ver_len;
    PUT_U32_BE(buf, off, crc32);
    memcpy(&buf[off], param->md5, IOT_OTA_MD5_MAX_LEN);
    off += IOT_OTA_MD5_MAX_LEN;
    return off;
}

/* 申请环形缓冲：首选 512KB，不够就降级到 64KB；都拿不到返回 false。 */
static bool stream_ring_alloc(mcu_stream_ctx_t *c)
{
    c->ring = (uint8_t *)app_mem_alloc_psram(STREAM_RING_SIZE);

    /* 前置条件：首选缓冲就申请到了，直接用满容量。 */
    if (c->ring)
    {
        c->ring_size = STREAM_RING_SIZE;
        return true;
    }
    joyinside_log_warn(TAG, "stream_start: %uKB ring OOM, fallback to %uKB",
                       (unsigned)(STREAM_RING_SIZE / 1024),
                       (unsigned)(STREAM_RING_SIZE_FALLBACK / 1024));
    c->ring = (uint8_t *)app_mem_alloc_psram(STREAM_RING_SIZE_FALLBACK);

    /* 前置条件：降级缓冲也申请不到。 */
    if (!c->ring)
    {
        joyinside_log_err(TAG, "stream_start: OOM (ring)");
        return false;
    }
    c->ring_size = STREAM_RING_SIZE_FALLBACK;
    return true;
}

/* 云端给了 32 位 MD5 才启用下载过程中的完整镜像校验。 */
static void stream_init_md5(mcu_stream_ctx_t *c, const xiot_ota_param_t *param)
{
    if (strlen(param->md5) != 32)
    {
        return;
    }
    mbedtls_md5_init(&c->md5_ctx);
    mbedtls_md5_starts(&c->md5_ctx);
    c->md5_init = true;
}

/* 申请上下文、环形缓冲和同步对象；任一步失败返回 NULL。 */
static mcu_stream_ctx_t *stream_ctx_alloc(const xiot_ota_param_t *param)
{
    /* c 是新建的流式会话上下文。 */
    mcu_stream_ctx_t *c = (mcu_stream_ctx_t *)app_mem_calloc_psram(1, sizeof(*c));

    /* 前置条件：上下文申请不到。 */
    if (!c)
    {
        joyinside_log_err(TAG, "stream_start: OOM (ctx)");
        return NULL;
    }
    /* 前置条件：环形缓冲申请不到（首选和降级都失败）。 */
    if (!stream_ring_alloc(c))
    {
        app_mem_free(c);
        return NULL;
    }
    c->lock = xSemaphoreCreateMutex();
    c->space_sem = xSemaphoreCreateBinary();

    /* 前置条件：同步对象建不出来。 */
    if (!c->lock || !c->space_sem)
    {
        joyinside_log_err(TAG, "stream_start: sem create failed");
        stream_ctx_free(c);
        return NULL;
    }
    memcpy(&c->params, param, sizeof(c->params));
    c->crc = CRC32_INIT_VALUE;
    stream_init_md5(c, param);
    return c;
}

/* 发布会话：同一时刻只允许一个流式会话。 */
static bool stream_publish(mcu_stream_ctx_t *c)
{
    xSemaphoreTake(s_stream_lock, portMAX_DELAY);

    /* 前置条件：已经有流式会话在跑，不能再建第二个。 */
    if (s_stream != NULL)
    {
        xSemaphoreGive(s_stream_lock);
        joyinside_log_err(TAG, "stream_start: session already active");
        return false;
    }
    s_stream = c;
    xSemaphoreGive(s_stream_lock);
    s_running = true;
    return true;
}

/* 撤销已发布会话；只有全局会话仍指向它时才清。 */
static void stream_unpublish(mcu_stream_ctx_t *c)
{
    s_running = false;
    xSemaphoreTake(s_stream_lock, portMAX_DELAY);

    /* 全局会话仍指向本上下文时才撤销，避免误清后续会话。 */
    if (s_stream == c)
    {
        s_stream = NULL;
    }
    xSemaphoreGive(s_stream_lock);
}

/* 起流式下载任务；建不起来返回 false。 */
static bool stream_task_start(mcu_stream_ctx_t *c)
{
    /* 前置条件：任务创建失败。 */
    if (app_task_create(&k_stream_task_spec, c, NULL) != ESP_OK)
    {
        joyinside_log_err(TAG, "stream_start: download task create failed");
        return false;
    }
    return true;
}

/* 发 WRITE_OTA_START 通知主机；入队失败就中止会话，由下载任务释放资源。 */
static int stream_notify_host(mcu_stream_ctx_t *c, xiot_ota_param_t *param)
{
    /* payload 是 WRITE_OTA_START 载荷，off 是它的长度。 */
    uint8_t payload[OTA_PAYLOAD_MAX_LEN] = { 0 };
    uint16_t off = 0;

    /* 流式下载完成前 CRC 未知，字段填 0，由主机用 MD5 校验。 */
    off = ota_put_image_desc(payload, 0, param, 0);
    joyinside_log_info(TAG, "MCU OTA streaming: version=%s size=%u (crc32=0, verify via md5)",
                       param->version, (unsigned)param->fireware_size);

    /* 前置条件：通知入队失败。 */
    if (!drv_at_uart_send(AT_CMD_WRITE_OTA_START, AT_CMD_WRITE_OTA_START_RSP,
                          payload, off, WRITE_OTA_START_RSP_TIMEOUT_MS,
                          write_ota_start_rsp, param))
    {
        joyinside_log_err(TAG, "WRITE_OTA_START enqueue failed");
        s_running = false;
        c->abort = true;
        xSemaphoreGive(c->space_sem);
        return -1;
    }
    return 0;
}

/**
 * @brief 创建 MCU 固件流式下载与 XMODEM 升级会话。
 * @param[in] user_data MCU OTA 参数，启动成功后参数归下载任务释放。
 * @return 0 表示会话启动成功，-1 表示参数无效、资源冲突或启动失败。
 */
int iot_xmodem_ota_stream_start(void *user_data)
{
    /* param 是本轮 MCU OTA 参数，交给下载任务后由它释放。 */
    xiot_ota_param_t *param = (xiot_ota_param_t *)user_data;
    /* c 是本次新建的流式会话。 */
    mcu_stream_ctx_t *c = NULL;

    /* 前置条件：参数、固件大小或运行环境不允许走流式入口。 */
    if (!is_stream_start_allowed(param))
    {
        return -1;
    }

    /* 第 1 步：申请上下文、环形缓冲和同步对象。 */
    c = stream_ctx_alloc(param);

    if (!c)
    {
        return -1;
    }
    /* 第 2 步：先发布会话再起任务，避免主机应答找不到会话。 */
    if (!stream_publish(c))
    {
        stream_ctx_free(c);
        return -1;
    }
    /* 第 3 步：起下载任务；建不起来就撤销发布会话并释放资源。 */
    if (!stream_task_start(c))
    {
        stream_unpublish(c);
        stream_ctx_free(c);
        return -1;
    }

    /* 第 4 步：通知主机固件已就绪；失败时由下载任务按 abort 收尾。 */
    return stream_notify_host(c, param);
}

/* ── 主机向本机请求通过 XMODEM 发送镜像（READ_OTA_START） ───────────────── */

/**
 * @brief 通知主机和云端 OTA 启动失败并取消流式会话。
 * @return 无返回值。
 */
static void read_ota_fail(void)
{
    /* 向主机及云端报告启动失败并终止流式会话。 */
    uint8_t fail = READ_OTA_START_FAIL; /* 返回主机的启动失败状态。 */
    drv_at_uart_raw_send(AT_CMD_READ_OTA_START_RSP, &fail, 1);
    iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_WRITE_FLASH_FAILED, 0);
    s_running = false;
    mcu_ota_end();
    stream_cancel();   /* 无流式会话时无副作用 */
}

/* 标记传输已启动、组好流式成功响应并打日志；返回载荷长度。 */
static uint16_t read_ota_announce_stream(mcu_stream_ctx_t *c, uint8_t *rsp)
{
    c->transfer_started = true;   /* 告诉下载任务的看门狗主机已请求 */
    rsp[0] = READ_OTA_START_SUCCESS;

    joyinside_log_info(TAG, "READ_OTA_START: streaming %u bytes (crc32=0, host verifies via md5)",
                       (unsigned)c->params.fireware_size);

    /* 流式下载完成前 CRC 未知，字段填 0，主机用 MD5 校验。 */
    return ota_put_image_desc(rsp, 1, &c->params, 0);
}

/* 流式启动失败的统一收尾：先记日志，再解锁、回失败给主机并取消会话。 */
static void read_ota_stream_abort(const char *reason)
{
    joyinside_log_err(TAG, "READ_OTA_START: %s", reason);
    xSemaphoreGive(s_stream_lock);
    read_ota_fail();
    stream_cancel();
}

/* 锁内发送成功响应并提交流式 XMODEM；失败时本函数已解锁并完成失败收尾。 */
static bool read_ota_stream_begin(mcu_stream_ctx_t *c, const uint8_t *rsp, uint16_t off)
{
    /* 前置条件：成功响应发不出去。 */
    if (!drv_at_uart_raw_send(AT_CMD_READ_OTA_START_RSP, rsp, off))
    {
        read_ota_stream_abort("send response failed; aborting");
        return false;
    }
    /* 前置条件：流式 XMODEM 准备失败。 */
    if (drv_at_uart_xmodem_prepare_stream(c->params.fireware_size, STREAM_BLOCK_SIZE,
                                          stream_get_block, c) != ESP_OK)
    {
        read_ota_stream_abort("xmodem prepare_stream failed; aborting");
        return false;
    }
    drv_at_uart_xmodem_commit();
    xSemaphoreGive(s_stream_lock);
    return true;
}

/* 有流式会话时从下载环供数；返回 true 表示这次请求已经处理完。 */
static bool read_ota_start_streaming(void)
{
    /* rsp 是回给主机的成功响应载荷，off 是它的长度。 */
    uint8_t rsp[OTA_PAYLOAD_MAX_LEN] = { 0 };
    uint16_t off = 0;
    /* c 是锁内取到的流式会话。 */
    mcu_stream_ctx_t *c = NULL;

    xSemaphoreTake(s_stream_lock, portMAX_DELAY);
    c = s_stream;

    /* 前置条件：没有流式会话或会话已中止，交给本地镜像流程。 */
    if (!c || c->abort)
    {
        xSemaphoreGive(s_stream_lock);
        return false;
    }
    /* 前置条件：主机重复请求，直接忽略。 */
    if (c->transfer_started)
    {
        joyinside_log_warn(TAG, "READ_OTA_START: duplicate request ignored");
        xSemaphoreGive(s_stream_lock);
        return true;
    }

    /* 第 1 步：标记传输已启动，组好成功响应。 */
    off = read_ota_announce_stream(c, rsp);

    /* 第 2 步：发响应并准备流式 XMODEM；失败时这一步已解锁并完成收尾。 */
    read_ota_stream_begin(c, rsp, off);
    return true;
}

/* 读回本地缓存的 OTA 参数、算 CRC 并准备 XMODEM；任一步失败返回 false。 */
static bool is_local_image_ready(xiot_ota_param_t *param)
{
    /* 前置条件：Flash 里没有 MCU OTA 参数。 */
    if (dev_info_get(KV_MCU_OTA_PARAMS, (char *)param, sizeof(*param)) != ESP_OK)
    {
        joyinside_log_err(TAG, "READ_OTA_START: no stored MCU OTA params");
        return false;
    }
    /* 前置条件：镜像 CRC32 算不出来。 */
    if (joyinside_calculate_file_crc32(param->fireware_path, param->fireware_size,
                                       &param->crc32) != 0)
    {
        joyinside_log_err(TAG, "READ_OTA_START: crc32 of %s failed", param->fireware_path);
        return false;
    }
    /* 前置条件：本地文件 XMODEM 准备失败。 */
    if (drv_at_uart_xmodem_prepare(param->fireware_path, param->fireware_size,
                                   XMODEM_BLOCK_SIZE) != ESP_OK)
    {
        joyinside_log_err(TAG, "READ_OTA_START: xmodem prepare failed");
        return false;
    }
    return true;
}

/* 组装本地成功响应、发给主机并提交 XMODEM 传输；失败时已回失败给主机。 */
static bool read_ota_local_commit(xiot_ota_param_t *param)
{
    /* rsp 是回给主机的成功响应载荷，off 是它的长度。 */
    uint8_t rsp[OTA_PAYLOAD_MAX_LEN] = { 0 };
    uint16_t off = 0;

    rsp[0] = READ_OTA_START_SUCCESS;
    /* 本地镜像 CRC 已知，直接填进响应。 */
    off = ota_put_image_desc(rsp, 1, param, param->crc32);

    joyinside_log_info(TAG, "READ_OTA_START: serving %s (%u bytes, crc32=0x%08X)",
                       param->fireware_path, (unsigned)param->fireware_size,
                       (unsigned)param->crc32);

    /* 前置条件：成功响应发不出去。 */
    if (!drv_at_uart_raw_send(AT_CMD_READ_OTA_START_RSP, rsp, off))
    {
        joyinside_log_err(TAG, "READ_OTA_START: send response failed; aborting");
        drv_at_uart_xmodem_abort();
        read_ota_fail();
        return false;
    }
    drv_at_uart_xmodem_commit();
    return true;
}

/* 本地模式：读回缓存的镜像参数，校验后交给 XMODEM 发送。 */
static void read_ota_start_local(void)
{
    /* param 是本地缓存固件的参数副本。 */
    xiot_ota_param_t *param = (xiot_ota_param_t *)app_mem_calloc_psram(1, sizeof(*param));

    /* 前置条件：参数内存申请不到。 */
    if (!param)
    {
        joyinside_log_err(TAG, "READ_OTA_START: OOM");
        read_ota_fail();
        return;
    }
    /* 前置条件：读参数、算 CRC、准备 XMODEM 任一步失败。 */
    if (!is_local_image_ready(param))
    {
        read_ota_fail();
        app_mem_free(param);
        return;
    }

    /* 第 1 步：发成功响应并提交传输；失败时这一步已回失败给主机。 */
    read_ota_local_commit(param);

    app_mem_free(param);
}

/**
 * @brief 处理主机读取 OTA 镜像请求并启动对应 XMODEM 发送流程。
 * @param[in] action_id 主机动作标识，本流程不使用。
 * @param[in] payload 主机请求载荷，可用于记录版本长度。
 * @param[in] len 主机请求载荷长度。
 * @param[in] ctx 回调上下文，本流程不使用。
 * @return 无返回值；升级启动结果通过主机和云端状态上报。
 */
static void on_read_ota_start(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx)
{
    (void)action_id;
    (void)ctx;

    /* 前置条件：声学测试正占着升级链路，直接回失败。 */
    if (iot_service_audio_test_active())
    {
        read_ota_fail();
        return;
    }

    /* 第 1 步：记下主机的请求，并停掉有声书。 */
    if (payload && len >= 1)
    {
        joyinside_log_info(TAG, "READ_OTA_START: host requested (ver_len=%u)", (unsigned)payload[0]);
    }
    app_event_post(APP_EVT_OTA_START); /* MCU 升级前停掉有声书 */

    /* 第 2 步：有流式会话就从下载环供数，没有就用本地缓存的镜像。 */
    if (read_ota_start_streaming())
    {
        return;
    }
    read_ota_start_local();
}

/* ── 传输完成后向云端报告 ───────────────────────────────────────────────── */

/**
 * @brief 处理 XMODEM 传输完成并向云端上报结果。
 * @param[in] success true 表示传输成功，false 表示传输失败。
 * @param[in] ctx 回调上下文，本处理流程不使用。
 * @return 无返回值。
 */
static void on_xmodem_done(bool success, void *ctx)
{
    /* 收敛传输状态并终止流式下载。 */
    (void)ctx;
    bool streaming = stream_is_active(); /* 完成时是否仍有流式会话。 */
    /* 没有流式会话负责后续清理时，直接清除运行标志。 */
    if (!streaming)
    {
        s_running = false;
    }
    mcu_ota_end();
    /* 发送器关闭后通知下载任务释放会话。 */
    stream_cancel();
    joyinside_log_info(TAG, "XMODEM OTA %s", success ? "success" : "failed");
    /* XMODEM 传输成功时，向云端上报完成。 */
    if (success)
    {
        iot_ota_state_report(NULL, OTA_STATE_SUCCESS, 0, 100);
    }
    /* XMODEM 传输失败时，向云端上报写入失败。 */
    else
    {
        iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_WRITE_FLASH_FAILED, 0);
    }
    /* 稍后异步刷新主机全量属性。 */
    iot_spec_arm_notify_all(10);
}

/**
 * @brief 创建流式会话锁并注册 OTA 相关回调。
 * @return 无返回值。
 */
void iot_xmodem_ota_init(void)
{
    /* 创建会话锁并注册升级与完成回调。 */
    s_stream_lock = xSemaphoreCreateMutex();
    svc_at_uart_set_ota_handler(on_read_ota_start, NULL);
    drv_at_uart_set_xmodem_done_cb(on_xmodem_done, NULL);
}
