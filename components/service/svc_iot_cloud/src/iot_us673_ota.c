#include "iot_us673_ota.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/idf_additions.h"

#include "joyinside_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_partition.h"
#include "esp_heap_caps.h"

#include "app_task.h"
#include "app_task_prio.h"
#include "app_event.h"
#include "drv_us673.h"
#include "iot_ota.h"
#include "joyinside_ota.h"

/* ====================== iot_us673_ota 框架卡 ========================
 * 职责：把 us673_ota 分区里的新固件按 CIAS 分包发给 US673，重试、校验、失败回滚；
 *       对端跑起新固件后完成 ESP32 侧激活，再整机重启。
 *
 *   来源（入口 3）            关键链路（本文件）                          去向（出口 3）
 * ① 云端/服务 ─► iot_us673_ota_start ─► 建任务 ─► us673_ota_task
 * ② 驱动收帧 ─► iot_us673_ota_on_rx_frame ─► 响应队列 ─► wait_resp
 * ③ 上电恢复 ─► iot_us673_ota_init ─► prepare_resume ─[有待升级镜像]─► iot_us673_ota_start
 *
 * [有待升级镜像] joyinside_us673_ota_prepare_resume() 返回 ESP_OK
 * 时序：OTA_START 握手 ─► 逐包 OTA_DATA + 等 ACK（每包最多 100 次）─► DATA_FINISH
 *       ─[成功]─► ESP32 激活 ─► 3 秒后 esp_restart
 *       ─[三轮都失败]─► 恢复启动项 + 上报失败 + 重启对端
 * 文件职责：CIAS 帧收发在 drv_us673 | 云端状态上报在 iot_ota.c
 * =================================================================== */

/* 当前模块的日志标签。 */
static const char *TAG = "iot_us673_ota";

/* 单包固件数据字节数；加 4 字节包序号后正好是 CIAS 线协议上限 1024。 */
#define CIAS_OTA_PKT_SIZE                 1020
/* 单包重试次数。 */
#define CIAS_OTA_MAX_RETRY                100
/* 单帧响应超时，单位毫秒。 */
#define CIAS_OTA_RESP_TIMEOUT_MS          5000
/* 最终提交确认超时，单位毫秒。 */
#define CIAS_OTA_FINISH_TIMEOUT_MS        120000
/* 包序号占的字节数，放在每包数据前。 */
#define CIAS_OTA_SEQ_LEN                  4
/* 分区读取按 4 字节对齐。 */
#define CIAS_OTA_ALIGN_BYTES              4

/* 整轮升级最多尝试次数。 */
#define US673_OTA_MAX_ATTEMPT             3
/* 响应队列深度。 */
#define US673_OTA_RESP_QUEUE_DEPTH        20
/* 重启对端前的下电保持时间，单位毫秒。 */
#define US673_OTA_POWER_OFF_DELAY_MS      300
/* 对端上电后等它启动的时间，单位毫秒。 */
#define US673_OTA_BOOT_DELAY_MS           1000
/* 升级成功到整机重启之间留的时间，单位毫秒。 */
#define US673_OTA_RESTART_DELAY_MS        3000
/* ESP32 侧激活的最大重试次数与间隔。 */
#define US673_OTA_COMPLETE_MAX_RETRY      3
#define US673_OTA_COMPLETE_RETRY_DELAY_MS 100
/* 回滚启动项失败后的重试间隔，单位毫秒。 */
#define US673_OTA_ROLLBACK_RETRY_DELAY_MS 1000
/* 百分比满值与进度日志分段粒度。 */
#define OTA_FULL_PCT                      100
#define OTA_PROGRESS_STEP                 10

/* OTA 响应消息，保存命令、载荷长度及最多 8 字节载荷。 */
typedef struct
{
    uint16_t cmd;                         /* 响应命令字。 */
    uint16_t len;                         /* data 中的有效字节数。 */
    uint8_t  data[8];                     /* 响应载荷，最多容纳序号等短数据。 */
} ota_resp_msg_t;

/* 一轮分包传输的进度状态：总包数、当前包序号、当前包有效长度、上次进度、起始时间。 */
typedef struct
{
    uint32_t total_pkts;                  /* 固件总包数。 */
    uint32_t seq;                         /* 当前发送包序号。 */
    int      cur_len;                     /* 当前包的有效固件字节数。 */
    int      last_pct;                    /* 上次已报告的进度百分比。 */
    int64_t  t_start_us;                  /* 数据传输起始时间，单位微秒。 */
} ota_tx_t;

/* 单个数据包这一轮发送的处理结论。 */
typedef enum
{
    OTA_PKT_RESULT_ACKED,                 /* 对端确认收到。 */
    OTA_PKT_RESULT_RETRY,                 /* 超时、校验错或非预期应答，需要重发。 */
    OTA_PKT_RESULT_FATAL,                 /* 对端明确报告失败，本轮作废。 */
} ota_pkt_result_t;

/* US673 OTA 的共享运行状态。 */
static struct
{
    bool                     running;     /* OTA 任务是否正在运行。 */
    uint32_t                 mcu_size;    /* 待传输固件的字节数。 */
    const esp_partition_t   *mcu_part;    /* 待传输固件所在分区。 */
    int                      result;      /* 0 表示成功，-1 表示失败。 */
} s_ota;

/* RX 处理器与 OTA 任务之间的响应队列。 */
static QueueHandle_t s_resp_queue;

/* 发送缓冲：前 4 字节放包序号，后面放这一包的固件数据。 */
static uint8_t s_pkt_buf[CIAS_OTA_SEQ_LEN + CIAS_OTA_PKT_SIZE];
/* 从固件分区读单包数据用的缓冲。 */
static uint8_t s_read_buf[CIAS_OTA_PKT_SIZE];

/* 任务函数在文件末尾定义，这里先声明给下面的任务目录引用。 */
static void us673_ota_task(void *arg);

/* 任务目录：一次升级起一个任务，任务结束后自删或重启整机。 */
static const app_task_spec_t k_us673_ota_task_spec =
{
    .name = "us673_ota",
    .fn = us673_ota_task,
    .stack_bytes = APP_TASK_STACK_US673_OTA,
    .priority = APP_TASK_PRIO_US673_OTA,
    .core_id = APP_TASK_CORE_ANY,
    .caps = MALLOC_CAP_INTERNAL,
};

/* ---------------------------- 工具小动作 ---------------------------- */

/**
 * @brief 将 US673 OTA 响应帧投递到响应队列。
 * @param[in] cmd CIAS 响应命令字。
 * @param[in] data 响应载荷地址，可为空。
 * @param[in] len 响应载荷字节数。
 * @param[in] ctx 驱动回调上下文，本函数不使用。
 * @return 无。
 */
static void iot_us673_ota_on_rx_frame(uint16_t cmd, const uint8_t *data, uint16_t len, void *ctx)
{
    /* msg 是待投递给任务的响应消息。 */
    ota_resp_msg_t msg =
    {
        0
    };

    (void)ctx;

    /* 前置条件：OTA 没在跑，或响应队列还没建。 */
    if (!s_ota.running || !s_resp_queue)
    {
        return;
    }
    /* 前置条件：命令不是本流程关心的任何一种响应。 */
    if (cmd != BYLE_CODEC_CIAS_OTA_START && cmd != BYLE_CODEC_OTA_DATA_OK
        && cmd != BYLE_CODEC_CIAS_OTA_SUCCESS && cmd != BYLE_CODEC_CIAS_OTA_FAIL
        && cmd != BYLE_CODEC_CIAS_OTA_CHECKSUM_ERROR && cmd != BYLE_CODEC_CIAS_OTA_DATA_FINISH)
    {
        return;
    }

    msg.cmd = cmd;
    msg.len = (len > sizeof(msg.data)) ? sizeof(msg.data) : len;

    /* 载荷非空且地址有效时复制响应数据。 */
    if (msg.len > 0 && data)
    {
        memcpy(msg.data, data, msg.len);
    }
    xQueueSend(s_resp_queue, &msg, 0);
}

/**
 * @brief 限时等待一条 OTA 响应并复制其载荷。
 * @param[out] cmd 接收响应命令字。
 * @param[out] buf 接收响应载荷的缓冲区。
 * @param[in] buf_len 缓冲区可写字节数。
 * @param[in] timeout_ms 等待响应的超时时间，单位毫秒。
 * @return 成功时返回复制字节数，超时返回 -1。
 */
static int wait_resp(uint16_t *cmd, uint8_t *buf, int buf_len, int timeout_ms)
{
    /* msg 是从响应队列收到的消息。 */
    ota_resp_msg_t msg;
    /* copy 是实际复制长度，取响应长度与缓冲区容量的较小值。 */
    int copy = 0;

    /* 前置条件：在指定超时时间内没收到消息。 */
    if (xQueueReceive(s_resp_queue, &msg, pdMS_TO_TICKS(timeout_ms)) != pdPASS)
    {
        return -1;
    }
    *cmd = msg.cmd;

    copy = (msg.len < buf_len) ? msg.len : buf_len;

    /* 有有效载荷时复制到调用方缓冲区。 */
    if (copy > 0)
    {
        memcpy(buf, msg.data, copy);
    }
    return copy;
}

/* 非首次尝试前重启对端，让它回到能重新握手的起始状态。 */
static void us673_ota_restart_chip(int attempt)
{
    joyinside_log_warn(TAG, "US673 OTA: restart chip before attempt %d/3", attempt);
    drv_us673_power_off();
    vTaskDelay(pdMS_TO_TICKS(US673_OTA_POWER_OFF_DELAY_MS));
    drv_us673_power_on();
    vTaskDelay(pdMS_TO_TICKS(US673_OTA_BOOT_DELAY_MS));
}

/* 丢弃队列里残留的响应，避免被当成这一轮的应答。 */
static void us673_ota_drain_responses(void)
{
    /* stale 接收被丢弃的过期响应。 */
    ota_resp_msg_t stale;

    while (xQueueReceive(s_resp_queue, &stale, 0) == pdPASS)
    {
    }
}

/* 按小端序把固件大小作为升级请求的第一帧发出去。 */
static void us673_ota_send_size(void)
{
    /* payload 是按小端序表示固件大小的握手载荷。 */
    uint8_t payload[CIAS_OTA_SEQ_LEN];

    payload[0] = s_ota.mcu_size & 0xFF;
    payload[1] = (s_ota.mcu_size >> 8) & 0xFF;
    payload[2] = (s_ota.mcu_size >> 16) & 0xFF;
    payload[3] = (s_ota.mcu_size >> 24) & 0xFF;
    drv_us673_cias_send_raw(BYLE_CODEC_CIAS_OTA_START, payload, CIAS_OTA_SEQ_LEN);
}

/* 输出固件起始 16 字节，便于传输前核对是不是同一份镜像。 */
static void us673_ota_dump_image_head(void)
{
    /* head 是固件起始内容的核对缓冲区。 */
    uint8_t head[16];

    esp_partition_read(s_ota.mcu_part, 0, head, sizeof(head));
    joyinside_log_info(TAG,
                       "US673 OTA: first 16B from flash: %02x %02x %02x %02x %02x %02x %02x %02x "
                       "%02x %02x %02x %02x %02x %02x %02x %02x",
                       head[0], head[1], head[2], head[3], head[4], head[5], head[6], head[7],
                       head[8], head[9], head[10], head[11], head[12], head[13], head[14],
                       head[15]);
}

/* 输出数据阶段的总耗时。 */
static void us673_ota_log_elapsed(int64_t t_start_us, uint32_t total_pkts)
{
    /* elapsed_ms 是数据阶段的总耗时，单位毫秒。 */
    uint32_t elapsed_ms = (uint32_t)((esp_timer_get_time() - t_start_us) / 1000);

    joyinside_log_info(TAG, "US673 OTA: data sent in %u.%03us (%u pkts)",
                       (unsigned)(elapsed_ms / 1000), (unsigned)(elapsed_ms % 1000),
                       (unsigned)total_pkts);
}

/* 进度跨过新的 10% 档位时输出一条。 */
static void us673_ota_log_progress(ota_tx_t *tx)
{
    /* pct 是当前已发完的包数占比。 */
    int pct = (int)((uint64_t)tx->seq * OTA_FULL_PCT / tx->total_pkts);

    if (pct / OTA_PROGRESS_STEP != tx->last_pct / OTA_PROGRESS_STEP)
    {
        tx->last_pct = pct;
        joyinside_log_info(TAG, "US673 OTA: %d%% (%u/%u)", pct, (unsigned)tx->seq,
                           (unsigned)tx->total_pkts);
    }
}

/* 输出对端失败响应里的载荷，没有载荷就只记失败命令。 */
static void us673_ota_log_fail_payload(int resp_len, const uint8_t *resp_buf)
{
    /* 前置条件：失败响应没有载荷。 */
    if (resp_len <= 0)
    {
        joyinside_log_err(TAG, "US673 OTA: device reported FAIL (no payload)");
        return;
    }
    joyinside_log_err(TAG,
                      "US673 OTA: device reported FAIL, payload(%dB): %02x %02x %02x %02x "
                      "%02x %02x %02x %02x",
                      resp_len, resp_buf[0], resp_buf[1], resp_buf[2], resp_buf[3],
                      resp_buf[4], resp_buf[5], resp_buf[6], resp_buf[7]);
}

/* ---------------------------- 状态操作 ---------------------------- */

/* 按对端返回的确认序号校准发送位置，避免丢包后整段错位。 */
static void us673_ota_apply_ack(ota_tx_t *tx, const uint8_t *resp_buf, int resp_len)
{
    /* ack_seq 是对端返回的小端序确认包序号。 */
    uint32_t ack_seq = 0;

    /* 前置条件：应答不足四字节，解析不出确认序号。 */
    if (resp_len < (int)CIAS_OTA_SEQ_LEN)
    {
        return;
    }
    ack_seq = resp_buf[0] | (resp_buf[1] << 8) | (resp_buf[2] << 16) | (resp_buf[3] << 24);

    /* 前置条件：对端确认的就是当前包，不用调整。 */
    if (ack_seq == tx->seq)
    {
        return;
    }
    joyinside_log_warn(TAG, "US673 OTA: ack_seq=%u != seq=%u, adjust", (unsigned)ack_seq,
                       (unsigned)tx->seq);
    tx->seq = ack_seq;
}

/* 按应答命令判断这一包是收到、该重发还是本轮作废。 */
static ota_pkt_result_t us673_ota_classify_ack(ota_tx_t *tx, int retry, uint16_t resp_cmd,
                                               const uint8_t *resp_buf, int resp_len)
{
    /* 对端确认收到：顺带按对端序号校准发送位置。 */
    if (resp_cmd == BYLE_CODEC_OTA_DATA_OK)
    {
        us673_ota_apply_ack(tx, resp_buf, resp_len);
        return OTA_PKT_RESULT_ACKED;
    }
    /* 对端说校验错：重发同一包。 */
    if (resp_cmd == BYLE_CODEC_CIAS_OTA_CHECKSUM_ERROR)
    {
        /* 前三次校验错留日志，后面不再刷屏。 */
        if (retry < 3)
        {
            joyinside_log_warn(TAG, "US673 OTA: seq=%u checksum err (retry %d)",
                               (unsigned)tx->seq, retry);
        }
        return OTA_PKT_RESULT_RETRY;
    }
    /* 对端明确报告升级失败：本轮作废。 */
    if (resp_cmd == BYLE_CODEC_CIAS_OTA_FAIL)
    {
        us673_ota_log_fail_payload(resp_len, resp_buf);
        return OTA_PKT_RESULT_FATAL;
    }
    /* 其它命令按非预期应答处理，前三次留诊断日志。 */
    if (retry < 3)
    {
        joyinside_log_warn(TAG, "US673 OTA: seq=%u unexpected resp cmd=0x%04X len=%d",
                           (unsigned)tx->seq, resp_cmd, resp_len);
    }
    return OTA_PKT_RESULT_RETRY;
}

/* 发当前包并等它的应答，给出下一轮该重试还是收工。 */
static ota_pkt_result_t us673_ota_send_and_wait_ack(ota_tx_t *tx, int retry)
{
    /* resp_cmd、resp_buf、resp_len 是这一帧的应答。 */
    uint16_t resp_cmd = 0;
    uint8_t resp_buf[64];
    int resp_len = 0;

    drv_us673_cias_send_raw(BYLE_CODEC_OTA_DATA, s_pkt_buf,
                            (uint16_t)(CIAS_OTA_SEQ_LEN + tx->cur_len));
    resp_len = wait_resp(&resp_cmd, resp_buf, sizeof(resp_buf), CIAS_OTA_RESP_TIMEOUT_MS);

    /* 前置条件：等应答超时。 */
    if (resp_len < 0)
    {
        /* 前三次和每 20 次重试各留一条日志，避免刷屏。 */
        if (retry < 3 || (retry % 20) == 0)
        {
            joyinside_log_warn(TAG, "US673 OTA: seq=%u no resp (retry %d)", (unsigned)tx->seq,
                               retry);
        }
        return OTA_PKT_RESULT_RETRY;
    }
    return us673_ota_classify_ack(tx, retry, resp_cmd, resp_buf, resp_len);
}

/* ---------------------------- 分包传输 ---------------------------- */

/* 从固件分区读一个分包填进发送缓冲；读失败返回 false。 */
static bool us673_ota_load_packet(ota_tx_t *tx)
{
    /* read_offset 是当前包在分区里的偏移，read_len 是它的有效字节数。 */
    uint32_t read_offset = tx->seq * CIAS_OTA_PKT_SIZE;
    int read_len = CIAS_OTA_PKT_SIZE;
    /* aligned_read_len 是按 4 字节对齐后的读取长度。 */
    int aligned_read_len = 0;

    /* 当前包跨过固件末尾时缩短为剩余字节数。 */
    if (read_offset + (uint32_t)read_len > s_ota.mcu_size)
    {
        read_len = (int)(s_ota.mcu_size - read_offset);
    }
    aligned_read_len = (read_len + CIAS_OTA_ALIGN_BYTES - 1) & ~(CIAS_OTA_ALIGN_BYTES - 1);

    /* 对齐后超过单包上限时截断到单包大小。 */
    if (aligned_read_len > CIAS_OTA_PKT_SIZE)
    {
        aligned_read_len = CIAS_OTA_PKT_SIZE;
    }
    /* 前置条件：分区读失败。 */
    if (esp_partition_read(s_ota.mcu_part, read_offset, s_read_buf, aligned_read_len) != ESP_OK)
    {
        joyinside_log_err(TAG, "US673 OTA: read partition fail at offset=%u len=%d",
                          (unsigned)read_offset, read_len);
        return false;
    }

    /* 前四字节是小端序包序号，后面是这一包的固件数据。 */
    s_pkt_buf[0] = tx->seq & 0xFF;
    s_pkt_buf[1] = (tx->seq >> 8) & 0xFF;
    s_pkt_buf[2] = (tx->seq >> 16) & 0xFF;
    s_pkt_buf[3] = (tx->seq >> 24) & 0xFF;
    memcpy(s_pkt_buf + CIAS_OTA_SEQ_LEN, s_read_buf, read_len);
    tx->cur_len = read_len;
    return true;
}

/* 反复发当前包直到对端确认；重试用尽或对端明确失败返回 false。 */
static bool us673_ota_send_with_retry(ota_tx_t *tx)
{
    /* retry 是当前包的重试序号。 */
    int retry = 0;

    for (retry = 0; retry < CIAS_OTA_MAX_RETRY; retry++)
    {
        /* result 是这一帧应答的处理结论。 */
        ota_pkt_result_t result = us673_ota_send_and_wait_ack(tx, retry);

        if (result == OTA_PKT_RESULT_ACKED)
        {
            return true;
        }
        if (result == OTA_PKT_RESULT_FATAL)
        {
            return false;
        }
        /* 超时、校验错或非预期应答，重发同一包。 */
    }
    joyinside_log_err(TAG, "US673 OTA: seq=%u retry %d times failed", (unsigned)tx->seq,
                      CIAS_OTA_MAX_RETRY);
    return false;
}

/* 发一个分包并按应答推进序号；重试用尽或对端报错返回 false。 */
static bool us673_ota_send_one_packet(ota_tx_t *tx)
{
    /* 前置条件：这一包读不出来。 */
    if (!us673_ota_load_packet(tx))
    {
        return false;
    }
    /* 前置条件：这一包重试用尽也没被确认。 */
    if (!us673_ota_send_with_retry(tx))
    {
        return false;
    }
    tx->seq++;
    us673_ota_log_progress(tx);
    return true;
}

/* 分包发完整个固件；任一步失败返回 false。 */
static bool us673_ota_send_data(void)
{
    /* tx 是一轮传输的进度状态。 */
    ota_tx_t tx =
    {
        0
    };

    tx.total_pkts = (s_ota.mcu_size + CIAS_OTA_PKT_SIZE - 1) / CIAS_OTA_PKT_SIZE;
    tx.last_pct = -1;
    tx.t_start_us = esp_timer_get_time();

    joyinside_log_info(TAG, "US673 OTA: start sending data, total_pkts=%u, mcu_size=%u",
                       (unsigned)tx.total_pkts, (unsigned)s_ota.mcu_size);
    us673_ota_dump_image_head();

    /* 逐包发送，直到发完或任一步失败。 */
    while (tx.seq < tx.total_pkts)
    {
        if (!us673_ota_send_one_packet(&tx))
        {
            return false;
        }
    }

    us673_ota_log_elapsed(tx.t_start_us, tx.total_pkts);
    return true;
}

/* ---------------------------- 升级步骤 ---------------------------- */

/* 发固件大小并等对端确认 OTA_START；超时、被拒或响应异常返回 false。 */
static bool us673_ota_handshake(void)
{
    /* resp_cmd 是握手响应命令字，resp_buf 是它的载荷，resp_len 是载荷长度。 */
    uint16_t resp_cmd = 0;
    uint8_t resp_buf[64];
    int resp_len = 0;

    us673_ota_send_size();
    resp_len = wait_resp(&resp_cmd, resp_buf, sizeof(resp_buf), CIAS_OTA_RESP_TIMEOUT_MS);

    /* 前置条件：没在时限内收到握手响应。 */
    if (resp_len < 0)
    {
        joyinside_log_err(TAG, "US673 OTA: OTA_START timeout");
        return false;
    }
    /* 前置条件：响应命令不是 OTA_START，视为握手被拒。 */
    if (resp_cmd != BYLE_CODEC_CIAS_OTA_START)
    {
        joyinside_log_err(TAG, "US673 OTA: OTA_START rejected, cmd=0x%04X", resp_cmd);
        return false;
    }

    /* 响应带载荷时打出来，便于核对对端版本。 */
    if (resp_len > 0)
    {
        joyinside_log_info(TAG,
                           "US673 OTA: OTA_START resp payload(%dB): "
                           "%02x %02x %02x %02x %02x %02x %02x %02x",
                           resp_len, resp_buf[0], resp_buf[1], resp_buf[2], resp_buf[3],
                           resp_buf[4], resp_buf[5], resp_buf[6], resp_buf[7]);
    }
    joyinside_log_info(TAG, "US673 OTA: device confirmed OTA_START");
    return true;
}

/* 提交传输并等最终确认；对端确认成功时把结果记为成功。 */
static bool us673_ota_finish(void)
{
    /* resp_cmd、resp_buf、resp_len 是最终确认的应答。 */
    uint16_t resp_cmd = 0;
    uint8_t resp_buf[64];
    int resp_len = 0;

    drv_us673_cias_send_raw(BYLE_CODEC_CIAS_OTA_DATA_FINISH, NULL, 0);
    resp_len = wait_resp(&resp_cmd, resp_buf, sizeof(resp_buf), CIAS_OTA_FINISH_TIMEOUT_MS);

    /* 前置条件：等最终确认超时。 */
    if (resp_len < 0)
    {
        joyinside_log_err(TAG, "US673 OTA: DATA_FINISH timeout");
        return false;
    }
    /* 对端确认成功才算这一轮成功。 */
    if (resp_cmd == BYLE_CODEC_CIAS_OTA_SUCCESS)
    {
        joyinside_log_info(TAG, "US673 OTA: success!");
        s_ota.result = 0;
        return true;
    }
    joyinside_log_err(TAG, "US673 OTA: fail, cmd=0x%04X", resp_cmd);
    return false;
}

/* 跑完一轮完整升级；成功返回 true。 */
static bool us673_ota_attempt(int attempt)
{
    /* 非首次尝试时先重启对端，回到能重新握手的起始状态。 */
    if (attempt > 1)
    {
        us673_ota_restart_chip(attempt);
    }
    us673_ota_drain_responses();

    joyinside_log_info(TAG, "US673 OTA: attempt %d/3, mcu_size=%u", attempt,
                       (unsigned)s_ota.mcu_size);
    s_ota.result = -1;
    s_ota.mcu_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                              ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "us673_ota");

    /* 前置条件：没找到固件分区。 */
    if (!s_ota.mcu_part)
    {
        joyinside_log_err(TAG, "US673 OTA: us673_ota partition not found");
        return false;
    }
    /* 前置条件：握手没通过。 */
    if (!us673_ota_handshake())
    {
        return false;
    }
    /* 前置条件：分包传输没发完。 */
    if (!us673_ota_send_data())
    {
        return false;
    }
    /* 收尾：提交并等最终确认。 */
    return us673_ota_finish();
}

/* ---------------------------- 结果收尾 ---------------------------- */

/* 失败但设备要继续运行时的收尾：停 OTA 通道、恢复配置、补发结束事件、删任务。 */
static void us673_ota_abort_running(void)
{
    s_ota.running = false;
    drv_us673_ota_abort();
    /* 对端已经重启，重新握手并恢复编解码与唤醒配置，避免本次上电内语音不可用。 */
    cias_config_after_ready();
    /* 补发 OTA 结束事件，解除 AI 云重连抑制并补投云连接请求。 */
    app_event_post(APP_EVT_MCU_OTA_END);
    vTaskDeleteWithCaps(NULL);
}

/* US673 升级成功：完成 ESP32 侧激活后重启整机；激活失败就按失败收尾。 */
static void us673_ota_finish_success(void)
{
    /* complete_err 是 ESP32 侧待激活状态的完成结果。 */
    esp_err_t complete_err = ESP_FAIL;
    /* i 是完成操作的重试序号。 */
    int i = 0;

    for (i = 0; i < US673_OTA_COMPLETE_MAX_RETRY && complete_err != ESP_OK; i++)
    {
        complete_err = joyinside_us673_ota_pending_complete();

        /* 这次没成功就等一下再试。 */
        if (complete_err != ESP_OK)
        {
            vTaskDelay(pdMS_TO_TICKS(US673_OTA_COMPLETE_RETRY_DELAY_MS));
        }
    }

    /* 前置条件：三次都没激活成功，设备继续跑但要上报失败。 */
    if (complete_err != ESP_OK)
    {
        joyinside_log_err(TAG, "US673 OTA success but ESP32 activation failed: %s",
                          esp_err_to_name(complete_err));
        us673_ota_abort_running();
        return;
    }
    joyinside_log_info(TAG, "US673 OTA success, restart in 3s");
    iot_ota_state_report(NULL, OTA_STATE_SUCCESS, 0, OTA_FULL_PCT);
    vTaskDelay(pdMS_TO_TICKS(US673_OTA_RESTART_DELAY_MS));
    esp_restart();
}

/* 三轮都失败：上报失败、把 ESP32 启动项恢复成当前运行分区、重启对端后收尾。 */
static void us673_ota_finish_failure(void)
{
    /* rollback_err 是恢复 ESP32 当前运行分区启动项的结果。 */
    esp_err_t rollback_err = ESP_OK;

    joyinside_log_err(TAG, "US673 OTA failed 3 times; keep pending for next power-on");

    while ((rollback_err = joyinside_ota_restore_running_boot()) != ESP_OK)
    {
        joyinside_log_err(TAG, "ESP32 boot rollback failed: %s; retrying",
                          esp_err_to_name(rollback_err));
        vTaskDelay(pdMS_TO_TICKS(US673_OTA_ROLLBACK_RETRY_DELAY_MS));
    }
    iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_UPDATE_FAILED, OTA_FULL_PCT);

    /* 对端重新上电，回到可用的旧固件。 */
    drv_us673_power_off();
    vTaskDelay(pdMS_TO_TICKS(US673_OTA_POWER_OFF_DELAY_MS));
    drv_us673_power_on();
    vTaskDelay(pdMS_TO_TICKS(US673_OTA_BOOT_DELAY_MS));

    us673_ota_abort_running();
}

/* ---------------------------- 对外 API ---------------------------- */

/* 确保响应队列可用，并倒掉上一轮残留的响应；建不出来返回错误。 */
static esp_err_t us673_ota_queue_prepare(void)
{
    /* 前置条件：队列还没建，先建一个。 */
    if (!s_resp_queue)
    {
        s_resp_queue = xQueueCreate(US673_OTA_RESP_QUEUE_DEPTH, sizeof(ota_resp_msg_t));

        /* 前置条件：队列建不出来。 */
        if (!s_resp_queue)
        {
            joyinside_log_err(TAG, "US673 OTA response queue allocation failed");
            return ESP_ERR_NO_MEM;
        }
    }
    us673_ota_drain_responses();
    return ESP_OK;
}

/* 需要时启动 OTA 通道；失败返回对应错误码。 */
static esp_err_t us673_ota_channel_start(void)
{
    /* err 是通道启动的结果。 */
    esp_err_t err = ESP_OK;

    /* 前置条件：通道已经在跑了，不用再启。 */
    if (drv_us673_is_ota_running())
    {
        return ESP_OK;
    }
    err = drv_us673_ota_begin();

    /* 前置条件：通道启动失败。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "US673 OTA channel takeover failed: %s", esp_err_to_name(err));
        return err;
    }
    return ESP_OK;
}

/* 起传输任务；建不起来就释放通道。 */
static esp_err_t us673_ota_task_spawn(void)
{
    /* 前置条件：任务创建失败。 */
    if (app_task_create(&k_us673_ota_task_spec, NULL, NULL) != ESP_OK)
    {
        joyinside_log_err(TAG, "US673 OTA task create failed");
        s_ota.running = false;
        drv_us673_ota_abort();
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/**
 * @brief 启动 US673 固件分包传输任务。
 * @param[in] mcu_size 待传输 US673 固件的字节数。
 * @return 成功返回 ESP_OK；状态冲突、资源不足或通道启动失败时返回对应错误。
 */
esp_err_t iot_us673_ota_start(uint32_t mcu_size)
{
    /* err 是本次启动的结果。 */
    esp_err_t err = ESP_OK;

    /* 前置条件：已有 OTA 任务在跑，拒绝重复启动。 */
    if (s_ota.running)
    {
        joyinside_log_warn(TAG, "US673 OTA already running");
        return ESP_ERR_INVALID_STATE;
    }

    /* 第 1 步：准备响应队列。 */
    err = us673_ota_queue_prepare();

    if (err != ESP_OK)
    {
        return err;
    }

    /* 第 2 步：记下本轮参数，需要时启动 OTA 通道。 */
    s_ota.running = true;
    s_ota.mcu_size = mcu_size;
    s_ota.result = -1;

    err = us673_ota_channel_start();

    /* 前置条件：通道起不来，把运行标记还回去。 */
    if (err != ESP_OK)
    {
        s_ota.running = false;
        return err;
    }

    /* 第 3 步：起传输任务。 */
    return us673_ota_task_spawn();
}

/**
 * @brief 查询 US673 OTA 是否正在运行。
 * @return 正在运行返回 true，否则返回 false。
 */
bool iot_us673_ota_is_running(void)
{
    return s_ota.running;
}

/**
 * @brief 注册 OTA 响应处理器并恢复未完成的升级。
 * @return 无。
 */
void iot_us673_ota_init(void)
{
    /* mcu_size 是待恢复固件的字节数，err 是查询待升级镜像的结果。 */
    uint32_t mcu_size = 0;
    esp_err_t err = ESP_OK;

    drv_us673_set_ota_frame_handler(iot_us673_ota_on_rx_frame, NULL);

    err = joyinside_us673_ota_prepare_resume(&mcu_size);

    /* 前置条件：没有待恢复的镜像，或查询结果就是"没找到"。 */
    if (err == ESP_ERR_NOT_FOUND)
    {
        return;
    }
    /* 前置条件：查询本身出错。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "US673 OTA pending check failed: %s", esp_err_to_name(err));
        return;
    }

    /* 第 1 步：找到完整待升级镜像，停掉有声书并把升级接着做完。 */
    joyinside_log_warn(TAG, "US673 OTA pending found, resume from flash (%u bytes)",
                       (unsigned)mcu_size);
    app_event_post(APP_EVT_OTA_START);
    err = iot_us673_ota_start(mcu_size);

    /* 恢复任务起不来时只记日志，留待下次上电再试。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "US673 OTA resume start failed: %s", esp_err_to_name(err));
    }
}

/* ---------------------------- RX 回调与任务 ---------------------------- */



/**
 * @brief 执行 US673 固件分包传输、重试及结果处理。
 * @param[in] arg 任务入口参数，本任务不使用。
 * @return 无；成功路径整机重启，其余路径任务自删。
 */
static void us673_ota_task(void *arg)
{
    (void)arg;

    /* 第 1 步：整轮重试，最多 3 次；任一次成功就停。 */
    for (int attempt = 1; attempt <= US673_OTA_MAX_ATTEMPT; attempt++)
    {
        if (us673_ota_attempt(attempt))
        {
            break;
        }
        /* 还有下一轮时留一条重试日志。 */
        if (attempt < US673_OTA_MAX_ATTEMPT)
        {
            joyinside_log_warn(TAG, "US673 OTA: attempt %d/3 failed, retrying", attempt);
        }
    }

    /* 第 2 步：按最终结果走成功（激活并重启）或失败（回滚启动项）收尾。 */
    if (s_ota.result == 0)
    {
        us673_ota_finish_success();
        return;
    }
    us673_ota_finish_failure();
}
