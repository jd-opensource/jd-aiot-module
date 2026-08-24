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
#include "xmodem.h"          /* joyinside_calculate_file_crc32 */
#include "xmodem_transmitter.h" /* 流式块源返回状态 */
#include "http_util.h"       /* streaming download */
#include "mbedtls/md5.h"
#include "at_cmd_ids.h"

#include "iot_ota.h"         /* xiot_ota_param_t, iot_ota_state_report, OTA_STATE_* */
#include "iot_spec.h"        /* iot_spec_arm_notify_all */
#include "joyinside_ota.h"         /* OTA_STATE_* codes */

static const char *TAG = "iot_xmodem_ota";

/* True across the whole logical MCU OTA; guards a second OTA / file delete.
   Set by the xcp worker (check-then-set is race-free on that single thread);
   cleared by the handshake callback, the transfer-end callback (RX task) or
   the streaming download worker when it aborts. Worker cleanup must confirm
   it still owns s_stream before clearing a later session. */
static volatile bool s_running;

static bool stream_is_active(void);

static void mcu_ota_end(void)
{
    app_event_post(APP_EVT_MCU_OTA_END);
}

bool iot_xmodem_ota_is_running(void)
{
    return s_running || stream_is_active();
}

#define READ_OTA_START_SUCCESS      0x01
#define READ_OTA_START_FAIL         0x00

#define WRITE_OTA_START_RSP_TIMEOUT_MS  400

/* Big-endian pack (AT command set wire byte order). */
#define PUT_U32_BE(buf, off, val)                          \
    do {                                                   \
        (buf)[(off)++] = (uint8_t)(((val) >> 24) & 0xFF);  \
        (buf)[(off)++] = (uint8_t)(((val) >> 16) & 0xFF);  \
        (buf)[(off)++] = (uint8_t)(((val) >> 8) & 0xFF);   \
        (buf)[(off)++] = (uint8_t)((val) & 0xFF);          \
    } while (0)

/* ── upgrade passthrough (streaming) ──────────────────────────────────────
 * Firmware > 1M cannot be staged in the /mcu partition, so the download and
 * the XMODEM push run concurrently: the download worker (its own task) pulls
 * HTTP chunks into a PSRAM ring, and the UART1 RX task (XMODEM transmitter)
 * drains blocks from the ring as the external host ACKs them. XMODEM-1K
 * (1024-byte blocks) is used so the larger image pushes faster.
 *
 * Lifecycle: the xcp worker creates the ctx (stream_start) and publishes it in
 * s_stream; the download worker OWNS it and frees it at its exit. Teardown is
 * always triggered by setting ctx->abort (handshake reject, transfer end,
 * download failure, host never requesting) — the worker notices within its
 * poll/recv bounds and frees. s_stream_lock serialises publish/unpublish and
 * the RX task's ctx use in the handshake.
 */

/* Ring 大一点: 下载远快于 115200 推送, 缓冲即"下载超前量", 也是 TCP 空闲期的间隔;
   512KB ≈ 45s 推送余量, 给下载失败重连/续传留窗口。 */
#define STREAM_RING_SIZE         (512 * 1024)  /* PSRAM ring between download and UART */
#define STREAM_RING_SIZE_FALLBACK (64 * 1024)  /* OOM 时降级 */
#define STREAM_BLOCK_SIZE        1024          /* XMODEM-1K block for >1M firmware */
#define STREAM_PUSH_TIMEOUT_MS   30000         /* producer: ring full this long -> abort */
#define STREAM_NO_REQUEST_MS     30000         /* downloaded but host never requested -> abort */
#define STREAM_DL_MAX_RETRY      8             /* 下载失败重试次数 (断点续传) */
#define STREAM_DL_RETRY_DELAY_MS 1000          /* 重试间隔 */

typedef struct {
    xiot_ota_param_t params;       /* snapshot of the OTA action (url/ver/md5/size) */
    uint8_t         *ring;         /* PSRAM ring buffer */
    size_t           ring_size;
    size_t           head;         /* producer index */
    size_t           tail;         /* consumer index */
    size_t           count;        /* bytes in ring */
    size_t           delivered;    /* bytes handed to the XMODEM transmitter (RX task only) */
    SemaphoreHandle_t lock;        /* ring index/count guard */
    SemaphoreHandle_t data_sem;    /* producer -> consumer: data or state changed */
    SemaphoreHandle_t space_sem;   /* consumer -> producer: ring space freed */
    volatile bool     download_done;
    volatile bool     download_ok;
    volatile bool     abort;       /* teardown requested; worker frees the ctx */
    volatile bool     transfer_started;  /* READ_OTA_START served and committed */
    uint32_t          dl_range_start;   /* 本次下载请求的起始偏移 (0=全量, >0=Range 续传) */
    uint32_t          skip;        /* 全量重下时丢弃的前缀字节数 (= 已推送 delivered) */
    bool              range_unsupported; /* 服务器已明确忽略 Range */
    uint32_t          crc;         /* running CRC32 (init 0xFFFFFFFF, final ^0xFFFFFFFF) */
    /* 最近一块的副本: XMODEM 主机 NACK / ACK 超时会重试同一块 (再次 get_block 同偏移)。
       环形缓冲是流式的, 已 pop 的数据无法重取, 所以必须缓存副本供重试, 否则重试时
       数据错位 -> CRC 必错 -> 5 次重试后 CAN 中止, 一次噪声就整场升级失败。 */
    uint8_t           last_block[STREAM_BLOCK_SIZE];
    uint32_t          last_block_offset;   /* 0xFFFFFFFF = 无副本 */
    bool              last_block_valid;
    mbedtls_md5_context md5_ctx;
    bool              md5_init;
    TaskHandle_t      task;
} mcu_stream_ctx_t;

/* Active streaming session (NULL when none). Guarded by s_stream_lock. */
static SemaphoreHandle_t s_stream_lock;
static mcu_stream_ctx_t *s_stream;

static void stream_cancel(void)
{
    mcu_stream_ctx_t *c;
    xSemaphoreTake(s_stream_lock, portMAX_DELAY);
    c = s_stream;
    if (c) {
        c->abort = true;
        /* Wake the worker if it is blocked on ring space / data. */
        xSemaphoreGive(c->data_sem);
        xSemaphoreGive(c->space_sem);
    }
    xSemaphoreGive(s_stream_lock);
}

/* True while a streaming session is published (lock-protected read). */
static bool stream_is_active(void)
{
    bool active;
    xSemaphoreTake(s_stream_lock, portMAX_DELAY);
    active = (s_stream != NULL);
    xSemaphoreGive(s_stream_lock);
    return active;
}

/* ── ring ───────────────────────────────────────────────────────────────── */

/* Push len bytes; blocks (polling abort) while the ring is full. 0 ok, -1 abort/timeout. */
static int stream_ring_push(mcu_stream_ctx_t *c, const uint8_t *data, size_t len)
{
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(STREAM_PUSH_TIMEOUT_MS);
    for (;;) {
        if (c->abort) {
            return -1;
        }
        xSemaphoreTake(c->lock, portMAX_DELAY);
        size_t space = c->ring_size - c->count;
        xSemaphoreGive(c->lock);
        if (space >= len) {
            break;
        }
        if (xTaskGetTickCount() > deadline) {
            joyinside_log_err(TAG, "stream: ring full timeout (transfer stalled?)");
            return -1;
        }
        xSemaphoreTake(c->space_sem, pdMS_TO_TICKS(50));
    }
    xSemaphoreTake(c->lock, portMAX_DELAY);
    for (size_t i = 0; i < len; i++) {
        c->ring[c->head] = data[i];
        c->head = (c->head + 1) % c->ring_size;
    }
    c->count += len;
    xSemaphoreGive(c->lock);
    return 0;
}

/* 清空环形缓冲。续传/重下前必须调用: ring 里残留的是旧下载的数据, 不清空的话
   消费端先消费残留、再消费续传推入的同一段数据 -> 接收端把一段写两次 ->
   固件内容错位 (实测: 16MB 固件续传后插入 473KB 重复段, 尾部全错位)。 */
static void stream_ring_reset(mcu_stream_ctx_t *c)
{
    xSemaphoreTake(c->lock, portMAX_DELAY);
    c->head = 0;
    c->tail = 0;
    c->count = 0;
    xSemaphoreGive(c->lock);
}

/* XMODEM 块源无数据时立即返回，保证 UART 任务能处理取消字节。 */
static int stream_get_block(uint32_t offset, uint8_t *buffer, size_t len, void *ctx)
{
    mcu_stream_ctx_t *c = (mcu_stream_ctx_t *)ctx;
    if (!c || c->abort) {
        return XMODEM_BLOCK_ERROR;
    }
    if (len > STREAM_BLOCK_SIZE) {
        joyinside_log_err(TAG, "stream: get_block len %u > %u", (unsigned)len,
                          (unsigned)STREAM_BLOCK_SIZE);
        return XMODEM_BLOCK_ERROR;
    }

    xSemaphoreTake(c->lock, portMAX_DELAY);
    if (c->abort || (c->download_done && !c->download_ok)) {
        xSemaphoreGive(c->lock);
        joyinside_log_err(TAG, "stream: source failed");
        return XMODEM_BLOCK_ERROR;
    }
    /* 主机重试时返回同一块数据。 */
    if (c->last_block_valid && offset == c->last_block_offset) {
        memcpy(buffer, c->last_block, len);
        xSemaphoreGive(c->lock);
        return XMODEM_BLOCK_READY;
    }

    size_t remaining = c->params.fireware_size - c->delivered;
    size_t need = (len < remaining) ? len : remaining;
    bool final_block = remaining <= len;
    bool have = (c->count >= need) && (!final_block || c->download_done);
    if (!have) {
        xSemaphoreGive(c->lock);
        return XMODEM_BLOCK_PENDING;
    }
    for (size_t i = 0; i < need; i++) {
        buffer[i] = c->ring[c->tail];
        c->tail = (c->tail + 1) % c->ring_size;
    }
    c->count -= need;
    c->delivered += need;
    xSemaphoreGive(c->lock);
    xSemaphoreGive(c->space_sem);

    if (need < len) {
        /* Final short block: pad with CTRL-Z as XMODEM requires. */
        memset(buffer + need, CTRL_Z, len - need);
    }
    /* 缓存副本: 若这一块发出去后被 NACK, 重试必须给出同样的数据。 */
    c->last_block_offset = offset;
    c->last_block_valid = true;
    memcpy(c->last_block, buffer, len);
    return XMODEM_BLOCK_READY;
}

/* ── download worker (owns and frees the ctx) ───────────────────────────── */

static int stream_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    mcu_stream_ctx_t *c = (mcu_stream_ctx_t *)param;
    if (!c || c->abort) {
        return -1;
    }
    /* Content-Length 语义:
       - 全量响应 (range_start=0, 或服务器忽略 Range 给了全量): == fireware_size
       - 206 续传: == fireware_size - dl_range_start
       服务器忽略 Range 时自动降级: 全量重下并丢弃已推送给主机的部分。 */
    if ((uint32_t)content_length == c->params.fireware_size) {
        if (c->dl_range_start > 0) {
            joyinside_log_warn(TAG, "stream: server ignores Range, full re-download, skip %u",
                               (unsigned)c->delivered);
            c->range_unsupported = true;
            c->skip = (uint32_t)c->delivered;
        }
    } else if ((uint32_t)content_length == c->params.fireware_size - c->dl_range_start) {
        /* 正常: 全量首下或 206 续传, skip 保持任务设置 */
    } else {
        joyinside_log_err(TAG, "stream: size mismatch: expect %u, got %d",
                          (unsigned)(c->params.fireware_size - c->dl_range_start), content_length);
        return -1;
    }

    /* 全量重下模式: 丢弃已推送给主机的部分 (offset 是文件内偏移)。 */
    if (c->skip > 0) {
        if (offset + len <= (int)c->skip) {
            return 0;   /* 整段都在已推送范围内 */
        }
        if (offset < (int)c->skip) {
            int drop = (int)c->skip - offset;
            buf += drop;
            len -= drop;
            offset += drop;
        }
    }
    if ((uint32_t)(offset + len) > c->params.fireware_size) {
        joyinside_log_err(TAG, "stream: overrun offset=%d len=%d size=%u",
                          offset, len, (unsigned)c->params.fireware_size);
        return -1;
    }
    c->crc = joyinside_calculate_crc32(c->crc, buf, (uint32_t)len);
    if (c->md5_init) {
        mbedtls_md5_update(&c->md5_ctx, buf, (size_t)len);
    }
    if (stream_ring_push(c, buf, (size_t)len) != 0) {
        return -1;
    }
    uint32_t downloaded = (uint32_t)(offset + len);
    uint32_t progress = (uint32_t)((uint64_t)downloaded * 100 / c->params.fireware_size);
    uint32_t previous = (uint32_t)((uint64_t)offset * 100 / c->params.fireware_size);
    if (progress == 100 || progress / 10 != previous / 10) {
        joyinside_log_info(TAG, "stream: download progress %u%% (%u/%u bytes)",
                           progress, downloaded, (unsigned)c->params.fireware_size);
    }
    xSemaphoreGive(c->data_sem);   /* wake hint for the consumer */
    return 0;
}

static void stream_download_task(void *arg)
{
    mcu_stream_ctx_t *c = (mcu_stream_ctx_t *)arg;

    /* 下载主循环: 失败自动续传/重下。大固件 + 115200 慢速推送 = 一次升级 20+ 分钟,
       长连接中途被断 (errno 128 之类) 是常态, 必须能从断点继续, 否则整个 OTA 白费。
       - 首次: 全量下载 (md5/crc 完整, 可做最终校验)
       - 失败后: Range 续传 (从已推送给主机的 delivered 处继续), md5/crc 不再完整 -> 跳过校验
       - 服务器不支持 Range: 全量重下, 丢弃已推送部分 (cb 按 content_length 自动识别) */
    int ret = -1;
    bool full = true;   /* 本次从头全量下载 */
    for (int attempt = 0; attempt <= STREAM_DL_MAX_RETRY && !c->abort; attempt++) {
        if (attempt > 0) {
            /* 重下前清掉旧下载的残留, 并把 consumed 语义统一到 delivered:
               之后 skip/续传起点 = delivered 才是稳定快照 (ring 空则消费端不会推进它),
               否则续传数据与残留重叠 -> 接收端重复写入同一段, 固件错位。 */
            stream_ring_reset(c);
        }
        if (full) {
            c->dl_range_start = 0;
            c->skip = (attempt == 0) ? 0 : (uint32_t)c->delivered;
            if (attempt == 0) {
                if (c->md5_init) {
                    mbedtls_md5_free(&c->md5_ctx);
                }
                c->md5_init = false;
                if (strlen(c->params.md5) == 32) {
                    mbedtls_md5_init(&c->md5_ctx);
                    mbedtls_md5_starts(&c->md5_ctx);
                    c->md5_init = true;
                }
                c->crc = 0xFFFFFFFF;
            } else {
                /* 重下会跳过已推送部分, md5/crc 不再完整, 不校验 */
                if (c->md5_init) {
                    mbedtls_md5_free(&c->md5_ctx);
                    c->md5_init = false;
                }
            }
        } else {
            c->dl_range_start = (uint32_t)c->delivered;
            c->skip = 0;
            c->md5_init = false;   /* 续传后 md5/crc 不完整, 跳过校验 */
        }
        joyinside_log_info(TAG, "stream: download attempt %d, offset=%u%s",
                 attempt, (unsigned)c->dl_range_start,
                 (full && attempt > 0) ? " (full re-download, skip pushed)" : "");

        ret = http_util_download(c->params.url, c->dl_range_start, stream_recv_cb, c);
        if (ret == 0 || c->abort) {
            break;
        }
        if (ret == HTTP_UTIL_ERR_RANGE_UNSUPPORTED) {
            c->range_unsupported = true;
        }
        full = c->range_unsupported || c->delivered == 0;
        joyinside_log_warn(TAG, "stream: download failed (attempt %d): %s, retry in %dms",
                 attempt, full ? "server has no Range support" : "will resume from offset",
                 STREAM_DL_RETRY_DELAY_MS);
        vTaskDelay(pdMS_TO_TICKS(STREAM_DL_RETRY_DELAY_MS));
    }

    if (ret == 0 && c->md5_init) {
        unsigned char digest[16];
        char md5_str[33] = {0};
        mbedtls_md5_finish(&c->md5_ctx, digest);
        static const char hex[] = "0123456789abcdef";
        for (int i = 0; i < 16; i++) {
            md5_str[i * 2]     = hex[(digest[i] >> 4) & 0x0F];
            md5_str[i * 2 + 1] = hex[digest[i] & 0x0F];
        }
        if (strcasecmp(c->params.md5, md5_str) != 0) {
            joyinside_log_err(TAG, "stream: MD5 mismatch: expect(%s) actual(%s)",
                              c->params.md5, md5_str);
            ret = -1;
        }
    }
    if (c->md5_init) {
        mbedtls_md5_free(&c->md5_ctx);
    }
    xSemaphoreTake(c->lock, portMAX_DELAY);
    c->download_ok = (ret == 0);
    c->download_done = true;
    xSemaphoreGive(c->lock);
    xSemaphoreGive(c->data_sem);   /* wake the consumer: stream ended (ok or not) */

    joyinside_log_info(TAG, "stream: download %s (%u bytes, crc32=0x%08X)",
             c->download_ok ? "done" : "failed", (unsigned)c->params.fireware_size,
             (unsigned)(c->crc ^ 0xFFFFFFFF));

    /* Watchdog: if the host never requested the image (or the download died
       before any request), nobody else will tear this session down. */
    TickType_t no_req_deadline = xTaskGetTickCount() + pdMS_TO_TICKS(STREAM_NO_REQUEST_MS);
    for (;;) {
        if (c->abort) {
            break;   /* teardown requested elsewhere (transfer end / handshake reject) */
        }
        if (!c->transfer_started) {
            if (c->download_done && !c->download_ok) {
                joyinside_log_err(TAG, "stream: download failed before the host requested");
                iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_DOWNLOAD_FAILED, 0);
                s_running = false;
                mcu_ota_end();
                c->abort = true;
                break;
            }
            if (c->download_done && xTaskGetTickCount() > no_req_deadline) {
                joyinside_log_warn(TAG, "stream: host never requested the image, aborting");
                iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_DOWNLOAD_FAILED, 0);
                s_running = false;
                mcu_ota_end();
                c->abort = true;
                break;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }

    /* The worker is the ctx owner: unpublish and free. Safe because abort was
       set by (or just now in) a path where the RX task no longer touches the
       ctx: handshake reject, transfer end (after the done callback), or the
       never-started watchdog above. */
    xSemaphoreTake(s_stream_lock, portMAX_DELAY);
    if (s_stream == c) {
        s_running = false;
        s_stream = NULL;
    }
    xSemaphoreGive(s_stream_lock);
    vSemaphoreDelete(c->lock);
    vSemaphoreDelete(c->data_sem);
    vSemaphoreDelete(c->space_sem);
    app_mem_free(c->ring);
    app_mem_free(c);
    joyinside_log_info(TAG, "stream: session cleaned up");
    /* 任务由 app_task_create(caps=0) 创建 (普通堆栈), 必须用 vTaskDelete 自删;
       vTaskDeleteWithCaps 只适用于 caps!=0 的任务, 对普通任务会 assert 崩溃。 */
    vTaskDelete(NULL);
}

/* ── us -> host: announce an available MCU firmware (WRITE_OTA_START) ──────── */

static void write_ota_start_rsp(const uint8_t *payload, uint16_t len, void *user_data)
{
    (void)len;
    /* Exactly one call: NULL payload = ack timeout. The transfer begins when the
       host sends READ_OTA_START. */
    if (payload == NULL) {
        joyinside_log_warn(TAG, "WRITE_OTA_START: host ack timeout");
        s_running = false;
        mcu_ota_end();
        if (stream_is_active()) {
            /* Streaming: the download worker keeps pulling into the ring; stop it
               and report, or it would hang forever waiting for a request. */
            iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_UPDATE_FAILED, 0);
            stream_cancel();
        }
    } else if (payload[0] == 0) {
        joyinside_log_info(TAG, "WRITE_OTA_START: host accepted");
        /* Keep s_running set: the host will request the image (READ_OTA_START). */
    } else {
        joyinside_log_warn(TAG, "WRITE_OTA_START: host busy (0x%02X)", payload[0]);
        s_running = false;
        mcu_ota_end();
        if (stream_is_active()) {
            iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_UPDATE_FAILED, 0);
            stream_cancel();
        }
    }
    app_mem_free(user_data);
}

int iot_xmodem_ota_start_at_protocol(void *user_data)
{
    if (user_data == NULL) {
        joyinside_log_err(TAG, "start_at_protocol: NULL param");
        return -1;
    }
    xiot_ota_param_t *param = (xiot_ota_param_t *)user_data;

    uint8_t payload[128] = {0};
    uint16_t off = 0;
    PUT_U32_BE(payload, off, param->fireware_size);
    uint8_t ver_len = (uint8_t)strnlen(param->version, IOT_OTA_VERSION_MAX_LEN);
    payload[off++] = ver_len;
    memcpy(&payload[off], param->version, ver_len);
    off += ver_len;
    PUT_U32_BE(payload, off, param->crc32);
    memcpy(&payload[off], param->md5, IOT_OTA_MD5_MAX_LEN);
    off += IOT_OTA_MD5_MAX_LEN;

    s_running = true;
    if (!drv_at_uart_send(AT_CMD_WRITE_OTA_START, AT_CMD_WRITE_OTA_START_RSP,
                          payload, off, WRITE_OTA_START_RSP_TIMEOUT_MS,
                          write_ota_start_rsp, param)) {
        /* Not enqueued -> callback never runs: free param and clear the flag here. */
        joyinside_log_err(TAG, "WRITE_OTA_START enqueue failed");
        s_running = false;
        app_mem_free(param);
        return -1;
    }
    return 0;
}

/* ── upgrade passthrough: stream_start ──────────────────────────────────── */

static void stream_ctx_free(mcu_stream_ctx_t *c)
{
    if (!c) {
        return;
    }
    if (c->lock) {
        vSemaphoreDelete(c->lock);
    }
    if (c->data_sem) {
        vSemaphoreDelete(c->data_sem);
    }
    if (c->space_sem) {
        vSemaphoreDelete(c->space_sem);
    }
    if (c->ring) {
        app_mem_free(c->ring);
    }
    app_mem_free(c);
}

int iot_xmodem_ota_stream_start(void *user_data)
{
    if (user_data == NULL) {
        joyinside_log_err(TAG, "stream_start: NULL param");
        return -1;
    }
    xiot_ota_param_t *param = (xiot_ota_param_t *)user_data;
    if (param->fireware_size <= MCU_FW_LOCAL_MAX_SIZE) {
        joyinside_log_err(TAG, "stream_start: size %u fits locally, use start_at_protocol",
                          (unsigned)param->fireware_size);
        return -1;   /* ownership stays with the caller */
    }
    if (!s_stream_lock) {
        joyinside_log_err(TAG, "stream_start: not initialised");
        return -1;
    }

    mcu_stream_ctx_t *c = (mcu_stream_ctx_t *)app_mem_calloc_psram(1, sizeof(*c));
    if (!c) {
        joyinside_log_err(TAG, "stream_start: OOM (ctx)");
        return -1;
    }
    c->ring = (uint8_t *)app_mem_alloc_psram(STREAM_RING_SIZE);
    if (!c->ring) {
        joyinside_log_warn(TAG, "stream_start: %uKB ring OOM, fallback to %uKB",
                           (unsigned)(STREAM_RING_SIZE / 1024),
                           (unsigned)(STREAM_RING_SIZE_FALLBACK / 1024));
        c->ring = (uint8_t *)app_mem_alloc_psram(STREAM_RING_SIZE_FALLBACK);
        if (!c->ring) {
            joyinside_log_err(TAG, "stream_start: OOM (ring)");
            app_mem_free(c);
            return -1;
        }
        c->ring_size = STREAM_RING_SIZE_FALLBACK;
    } else {
        c->ring_size = STREAM_RING_SIZE;
    }
    c->lock = xSemaphoreCreateMutex();
    c->data_sem = xSemaphoreCreateBinary();
    c->space_sem = xSemaphoreCreateBinary();
    if (!c->lock || !c->data_sem || !c->space_sem) {
        joyinside_log_err(TAG, "stream_start: sem create failed");
        stream_ctx_free(c);
        return -1;
    }
    memcpy(&c->params, param, sizeof(c->params));
    c->crc = 0xFFFFFFFF;
    if (strlen(param->md5) == 32) {
        mbedtls_md5_init(&c->md5_ctx);
        mbedtls_md5_starts(&c->md5_ctx);
        c->md5_init = true;
    }

    /* Publish the session before anything can answer on its behalf. */
    xSemaphoreTake(s_stream_lock, portMAX_DELAY);
    if (s_stream != NULL) {
        xSemaphoreGive(s_stream_lock);
        joyinside_log_err(TAG, "stream_start: session already active");
        stream_ctx_free(c);
        return -1;
    }
    s_stream = c;
    xSemaphoreGive(s_stream_lock);

    s_running = true;

    app_task_spec_t spec = {
        .name        = "mcu_stream",
        .fn          = stream_download_task,
        .stack_bytes = APP_TASK_STACK_OTA,
        .priority    = APP_TASK_PRIO_OTA,
        .core_id     = APP_TASK_CORE_ANY,
        .caps        = 0,
    };
    if (app_task_create(&spec, c, &c->task) != ESP_OK) {
        joyinside_log_err(TAG, "stream_start: download task create failed");
        s_running = false;
        xSemaphoreTake(s_stream_lock, portMAX_DELAY);
        if (s_stream == c) {
            s_stream = NULL;
        }
        xSemaphoreGive(s_stream_lock);
        stream_ctx_free(c);
        return -1;
    }

    /* WRITE_OTA_START: crc32=0 (unknown until the download ends; the md5 in the
       same frame is what the host can verify against). */
    uint8_t payload[128] = {0};
    uint16_t off = 0;
    PUT_U32_BE(payload, off, param->fireware_size);
    uint8_t ver_len = (uint8_t)strnlen(param->version, IOT_OTA_VERSION_MAX_LEN);
    payload[off++] = ver_len;
    memcpy(&payload[off], param->version, ver_len);
    off += ver_len;
    PUT_U32_BE(payload, off, 0);
    memcpy(&payload[off], param->md5, IOT_OTA_MD5_MAX_LEN);
    off += IOT_OTA_MD5_MAX_LEN;

    joyinside_log_info(TAG, "MCU OTA streaming: version=%s size=%u (crc32=0, verify via md5)",
             param->version, (unsigned)param->fireware_size);
    if (!drv_at_uart_send(AT_CMD_WRITE_OTA_START, AT_CMD_WRITE_OTA_START_RSP,
                          payload, off, WRITE_OTA_START_RSP_TIMEOUT_MS,
                          write_ota_start_rsp, param)) {
        /* Not enqueued -> the response callback never runs (per the API contract
           the param stays with the caller); stop the worker, which frees the ctx. */
        joyinside_log_err(TAG, "WRITE_OTA_START enqueue failed");
        s_running = false;
        c->abort = true;
        xSemaphoreGive(c->data_sem);
        xSemaphoreGive(c->space_sem);
        return -1;
    }
    return 0;
}

/* ── host -> us: serve the image over XMODEM (READ_OTA_START) ──────────────── */

/* Terminal failure: tell the host the start failed, report OTA failure to the cloud, clear flag. */
static void read_ota_fail(void)
{
    uint8_t fail = READ_OTA_START_FAIL;
    drv_at_uart_raw_send(AT_CMD_READ_OTA_START_RSP, &fail, 1);
    iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_WRITE_FLASH_FAILED, 0);
    s_running = false;
    mcu_ota_end();
    stream_cancel();   /* no-op unless a streaming session is published */
}

static void on_read_ota_start(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx)
{
    (void)action_id;
    (void)ctx;
    if (payload && len >= 1) {
        joyinside_log_info(TAG, "READ_OTA_START: host requested (ver_len=%u)", (unsigned)payload[0]);
    }
    app_event_post(APP_EVT_OTA_START);   /* stop audiobook before MCU XMODEM OTA */

    /* Streaming session active: serve the image straight from the download ring.
       The session context is published by the xcp worker and freed only by the
       download worker after abort, so it is valid while we hold the lock here. */
    xSemaphoreTake(s_stream_lock, portMAX_DELAY);
    mcu_stream_ctx_t *c = s_stream;
    if (c && !c->abort) {
        if (c->transfer_started) {
            joyinside_log_warn(TAG, "READ_OTA_START: duplicate request ignored");
            xSemaphoreGive(s_stream_lock);
            return;
        }
        c->transfer_started = true;   /* tell the watchdog the host is here */
        uint8_t rsp[128] = {0};
        uint16_t off = 0;
        rsp[off++] = READ_OTA_START_SUCCESS;
        PUT_U32_BE(rsp, off, c->params.fireware_size);
        uint8_t ver_len = (uint8_t)strnlen(c->params.version, IOT_OTA_VERSION_MAX_LEN);
        rsp[off++] = ver_len;
        memcpy(&rsp[off], c->params.version, ver_len);
        off += ver_len;
        PUT_U32_BE(rsp, off, 0);   /* streaming: CRC unknown until the download ends */
        memcpy(&rsp[off], c->params.md5, IOT_OTA_MD5_MAX_LEN);
        off += IOT_OTA_MD5_MAX_LEN;

        joyinside_log_info(TAG, "READ_OTA_START: streaming %u bytes (crc32=0, host verifies via md5)",
                 (unsigned)c->params.fireware_size);
        if (!drv_at_uart_raw_send(AT_CMD_READ_OTA_START_RSP, rsp, off)) {
            joyinside_log_err(TAG, "READ_OTA_START: send response failed; aborting");
            xSemaphoreGive(s_stream_lock);
            read_ota_fail();
            stream_cancel();
            return;
        }
        if (drv_at_uart_xmodem_prepare_stream(c->params.fireware_size, STREAM_BLOCK_SIZE,
                                              stream_get_block, c) != ESP_OK) {
            joyinside_log_err(TAG, "READ_OTA_START: xmodem prepare_stream failed; aborting");
            xSemaphoreGive(s_stream_lock);
            read_ota_fail();
            stream_cancel();
            return;
        }
        drv_at_uart_xmodem_commit();
        xSemaphoreGive(s_stream_lock);
        return;
    }
    xSemaphoreGive(s_stream_lock);

    xiot_ota_param_t *param = (xiot_ota_param_t *)app_mem_calloc_psram(1, sizeof(*param));
    if (!param) {
        joyinside_log_err(TAG, "READ_OTA_START: OOM");
        read_ota_fail();
        return;
    }

    if (dev_info_get(KV_MCU_OTA_PARAMS, (char *)param, sizeof(*param)) != ESP_OK) {
        joyinside_log_err(TAG, "READ_OTA_START: no stored MCU OTA params");
        read_ota_fail();
        app_mem_free(param);
        return;
    }
    if (joyinside_calculate_file_crc32(param->fireware_path, param->fireware_size, &param->crc32) != 0) {
        joyinside_log_err(TAG, "READ_OTA_START: crc32 of %s failed", param->fireware_path);
        read_ota_fail();
        app_mem_free(param);
        return;
    }

    /* Prepare the transmitter (the only fallible step) while still in AT mode.
       Local mode serves <=1M firmware, so XMODEM-128 blocks are used. */
    if (drv_at_uart_xmodem_prepare(param->fireware_path, param->fireware_size,
                                   XMODEM_BLOCK_SIZE) != ESP_OK) {
        joyinside_log_err(TAG, "READ_OTA_START: xmodem prepare failed");
        read_ota_fail();
        app_mem_free(param);
        return;
    }

    /* Send the success response, then commit (drains this frame to the wire first). */
    uint8_t rsp[128] = {0};
    uint16_t off = 0;
    rsp[off++] = READ_OTA_START_SUCCESS;
    PUT_U32_BE(rsp, off, param->fireware_size);
    uint8_t ver_len = (uint8_t)strnlen(param->version, IOT_OTA_VERSION_MAX_LEN);
    rsp[off++] = ver_len;
    memcpy(&rsp[off], param->version, ver_len);
    off += ver_len;
    PUT_U32_BE(rsp, off, param->crc32);
    memcpy(&rsp[off], param->md5, IOT_OTA_MD5_MAX_LEN);
    off += IOT_OTA_MD5_MAX_LEN;

    joyinside_log_info(TAG, "READ_OTA_START: serving %s (%u bytes, crc32=0x%08X)",
             param->fireware_path, (unsigned)param->fireware_size, (unsigned)param->crc32);
    if (!drv_at_uart_raw_send(AT_CMD_READ_OTA_START_RSP, rsp, off)) {
        joyinside_log_err(TAG, "READ_OTA_START: send response failed; aborting");
        drv_at_uart_xmodem_abort();
        read_ota_fail();
        app_mem_free(param);
        return;
    }
    drv_at_uart_xmodem_commit();
    app_mem_free(param);
}

/* ── transfer completion -> report to cloud ───────────────────────────────── */

static void on_xmodem_done(bool success, void *ctx)
{
    (void)ctx;
    bool streaming = stream_is_active();
    if (!streaming) {
        s_running = false;
    }
    mcu_ota_end();
    /* Streaming session: stop the download worker (it frees the ctx). Runs after
       the transmitter closed, so this is the last touch of the session state. */
    stream_cancel();
    joyinside_log_info(TAG, "XMODEM OTA %s", success ? "success" : "failed");
    if (success) {
        iot_ota_state_report(NULL, OTA_STATE_SUCCESS, 0, 100);
    } else {
        iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_WRITE_FLASH_FAILED, 0);
    }
    /* Re-poll the host's full property set shortly after (one-shot, non-blocking). */
    iot_spec_arm_notify_all(10);
}

void iot_xmodem_ota_init(void)
{
    s_stream_lock = xSemaphoreCreateMutex();
    svc_at_uart_set_ota_handler(on_read_ota_start, NULL);
    drv_at_uart_set_xmodem_done_cb(on_xmodem_done, NULL);
}
