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

/* 当前模块的日志标签。 */
static const char *TAG = "iot_us673_ota";

/* 载荷由 seq（4 字节）和数据组成，须符合 CIAS 线协议上限（DRV_US673_FEED_MAX_LEN = 1024）。 */
#define CIAS_OTA_PKT_SIZE 1020
#define CIAS_OTA_MAX_RETRY 100            /* 单包重试次数 */
#define CIAS_OTA_RESP_TIMEOUT_MS 5000     /* 单帧响应超时 */
#define CIAS_OTA_FINISH_TIMEOUT_MS 120000 /* 最终提交确认超时 */

/* US673 OTA 任务的共享运行状态。 */
static struct
{
    bool running;                    /* OTA 任务是否正在运行。 */
    uint32_t mcu_size;               /* 待传输固件的字节数。 */
    const esp_partition_t *mcu_part; /* 待传输固件所在分区。 */
    int result;                      /* 0 表示成功，-1 表示失败。 */
} _g;

/* OTA 响应消息，保存命令、载荷长度及最多 8 字节载荷。 */
typedef struct
{
    uint16_t cmd;    /* 响应命令字。 */
    uint16_t len;    /* data 中的有效字节数。 */
    uint8_t data[8]; /* 响应载荷，最多容纳序号等短数据。 */
} ota_resp_msg_t;

/* RX 处理器与 OTA 任务之间的响应队列。 */
static QueueHandle_t _resp_queue;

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
    (void)ctx;

    /* OTA 未运行或响应队列未创建时忽略帧。 */
    if (!_g.running || !_resp_queue)
    {
        return;
    }

    /* 仅接收开始、包确认、成功、失败、校验错误或传输结束响应。 */
    if (cmd == BYLE_CODEC_CIAS_OTA_START || cmd == BYLE_CODEC_OTA_DATA_OK ||
        cmd == BYLE_CODEC_CIAS_OTA_SUCCESS || cmd == BYLE_CODEC_CIAS_OTA_FAIL ||
        cmd == BYLE_CODEC_CIAS_OTA_CHECKSUM_ERROR || cmd == BYLE_CODEC_CIAS_OTA_DATA_FINISH)
    {
        /* 当前待投递的响应消息。 */
        ota_resp_msg_t msg =
        {
            0
        };
        msg.cmd = cmd;
        msg.len = (len > sizeof(msg.data)) ? sizeof(msg.data) : len;

        /* 载荷非空且数据地址有效时复制响应数据。 */
        if (msg.len > 0 && data)
        {
            memcpy(msg.data, data, msg.len);
        }
        xQueueSend(_resp_queue, &msg, 0);
    }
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
    /* 从响应队列接收的消息。 */
    ota_resp_msg_t msg;

    /* 在指定超时时间内未收到消息时返回失败。 */
    if (xQueueReceive(_resp_queue, &msg, pdMS_TO_TICKS(timeout_ms)) != pdPASS)
    {
        return -1;
    }
    *cmd = msg.cmd;

    /* 实际复制长度，取响应长度与缓冲区容量的较小值。 */
    int copy = (msg.len < buf_len) ? msg.len : buf_len;

    /* 有有效载荷时复制到调用方缓冲区。 */
    if (copy > 0)
    {
        memcpy(buf, msg.data, copy);
    }
    return copy;
}

/**
 * @brief 执行 US673 固件分包传输、重试及结果处理。
 * @param[in] arg 任务入口参数，本任务不使用。
 * @return 无。
 */
static void us673_ota_task(void *arg)
{
    (void)arg;

    /* 当前整次升级尝试次数。 */
    int attempt = 0;

retry_attempt:
    attempt++;

    /* 非首次尝试时重启 US673，恢复升级起始状态。 */
    if (attempt > 1)
    {
        joyinside_log_warn(TAG, "US673 OTA: restart chip before attempt %d/3", attempt);
        drv_us673_power_off();
        vTaskDelay(pdMS_TO_TICKS(300));
        drv_us673_power_on();
        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    /* 重试前接收并丢弃的过期响应。 */
    ota_resp_msg_t stale;
    while (xQueueReceive(_resp_queue, &stale, 0) == pdPASS)
    {
    }

    joyinside_log_info(TAG, "US673 OTA: attempt %d/3, mcu_size=%u", attempt, (unsigned)_g.mcu_size);
    _g.result = -1;

    _g.mcu_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "us673_ota");

    /* 未找到固件分区时结束本次尝试。 */
    if (!_g.mcu_part)
    {
        joyinside_log_err(TAG, "US673 OTA: us673_ota partition not found");
        goto attempt_done;
    }

    /* 发送固件大小。 */
    {
        /* 按小端序承载固件大小的握手载荷。 */
        uint8_t payload[4];
        payload[0] = _g.mcu_size & 0xFF;
        payload[1] = (_g.mcu_size >> 8) & 0xFF;
        payload[2] = (_g.mcu_size >> 16) & 0xFF;
        payload[3] = (_g.mcu_size >> 24) & 0xFF;
        drv_us673_cias_send_raw(BYLE_CODEC_CIAS_OTA_START, payload, 4);
    }

    /* 等待并校验升级握手响应。 */
    {
        /* 握手响应命令字。 */
        uint16_t resp_cmd;
        /* 握手响应载荷缓冲区。 */
        uint8_t resp_buf[64];
        /* 握手响应的实际载荷长度。 */
        int resp_len = wait_resp(&resp_cmd, resp_buf, sizeof(resp_buf), CIAS_OTA_RESP_TIMEOUT_MS);

        /* 未在期限内收到握手响应时结束本次尝试。 */
        if (resp_len < 0)
        {
            joyinside_log_err(TAG, "US673 OTA: OTA_START timeout");
            goto attempt_done;
        }

        /* 响应命令不是 OTA_START 时视为握手被拒绝。 */
        if (resp_cmd != BYLE_CODEC_CIAS_OTA_START)
        {
            joyinside_log_err(TAG, "US673 OTA: OTA_START rejected, cmd=0x%04X", resp_cmd);
            goto attempt_done;
        }

        /* 响应包含载荷时输出载荷内容。 */
        if (resp_len > 0)
        {
            joyinside_log_info(TAG,
                               "US673 OTA: OTA_START resp payload(%dB): %02x %02x %02x %02x %02x %02x %02x %02x",
                               resp_len,
                               resp_buf[0],
                               resp_buf[1],
                               resp_buf[2],
                               resp_buf[3],
                               resp_buf[4],
                               resp_buf[5],
                               resp_buf[6],
                               resp_buf[7]);
        }
        joyinside_log_info(TAG, "US673 OTA: device confirmed OTA_START");
    }

    /* 分包读取固件，逐包发送并校验应答。 */
    {
        /* 固件传输总包数。 */
        uint32_t total_pkts = (_g.mcu_size + CIAS_OTA_PKT_SIZE - 1) / CIAS_OTA_PKT_SIZE;
        /* 当前发送包序号。 */
        uint32_t seq = 0;
        /* 上次已报告的进度百分比。 */
        int last_pct = -1;
        /* 数据传输起始时间，单位微秒。 */
        int64_t t_start = esp_timer_get_time();
        /* CIAS 包缓冲区，前四字节保存包序号。 */
        static uint8_t pkt_buf[4 + CIAS_OTA_PKT_SIZE];
        /* 从固件分区读取单包数据的缓冲区。 */
        static uint8_t read_buf[CIAS_OTA_PKT_SIZE];

        joyinside_log_info(
            TAG, "US673 OTA: start sending data, total_pkts=%u, mcu_size=%u", (unsigned)total_pkts, (unsigned)_g.mcu_size);

        /* 读取并输出固件起始内容，用于传输前核对。 */
        {
            /* 固件起始内容的核对缓冲区。 */
            uint8_t verify_buf[16];
            esp_partition_read(_g.mcu_part, 0, verify_buf, sizeof(verify_buf));
            joyinside_log_info(TAG,
                               "US673 OTA: first 16B from flash: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",
                               verify_buf[0],
                               verify_buf[1],
                               verify_buf[2],
                               verify_buf[3],
                               verify_buf[4],
                               verify_buf[5],
                               verify_buf[6],
                               verify_buf[7],
                               verify_buf[8],
                               verify_buf[9],
                               verify_buf[10],
                               verify_buf[11],
                               verify_buf[12],
                               verify_buf[13],
                               verify_buf[14],
                               verify_buf[15]);
        }

        while (seq < total_pkts)
        {
            /* 当前包在固件分区中的读取偏移。 */
            uint32_t read_offset = seq * CIAS_OTA_PKT_SIZE;
            /* 当前包的实际固件字节数。 */
            int read_len = CIAS_OTA_PKT_SIZE;

            /* 当前包跨过固件末尾时缩短为剩余字节数。 */
            if (read_offset + read_len > _g.mcu_size)
            {
                read_len = _g.mcu_size - read_offset;
            }

            /* 当前包按四字节对齐后的分区读取长度。 */
            int aligned_read_len = (read_len + 3) & ~3;

            /* 对齐后长度超过单包上限时截断到单包大小。 */
            if (aligned_read_len > CIAS_OTA_PKT_SIZE)
            {
                aligned_read_len = CIAS_OTA_PKT_SIZE;
            }

            /* 当前包的分区读取结果。 */
            esp_err_t err = esp_partition_read(_g.mcu_part, read_offset, read_buf, aligned_read_len);

            /* 分区读取失败时结束本次尝试。 */
            if (err != ESP_OK)
            {
                joyinside_log_err(TAG, "US673 OTA: read partition fail at offset=%u len=%d", (unsigned)read_offset, read_len);
                goto attempt_done;
            }

            pkt_buf[0] = seq & 0xFF;
            pkt_buf[1] = (seq >> 8) & 0xFF;
            pkt_buf[2] = (seq >> 16) & 0xFF;
            pkt_buf[3] = (seq >> 24) & 0xFF;
            memcpy(pkt_buf + 4, read_buf, read_len);

            /* 当前数据包是否已获得有效确认。 */
            bool ok = false;

            /* 当前数据包的重试序号。 */
            for (int retry = 0; retry < CIAS_OTA_MAX_RETRY; retry++)
            {
                drv_us673_cias_send_raw(BYLE_CODEC_OTA_DATA, pkt_buf, (uint16_t)(4 + read_len));

                /* 数据包响应命令字。 */
                uint16_t resp_cmd;
                /* 数据包响应载荷缓冲区。 */
                uint8_t resp_buf[64];
                /* 数据包响应的实际载荷长度。 */
                int resp_len = wait_resp(&resp_cmd, resp_buf, sizeof(resp_buf), CIAS_OTA_RESP_TIMEOUT_MS);

                /* 响应超时时按前 3 次或每 20 次重试记录日志后重试。 */
                if (resp_len < 0)
                {
                    /* 重试序号小于 3，或重试序号为 20 的倍数时记录超时。 */
                    if (retry < 3 || (retry % 20) == 0)
                    {
                        joyinside_log_warn(TAG, "US673 OTA: seq=%u no resp (retry %d)", (unsigned)seq, retry);
                    }
                    continue;
                }

                /* 收到数据包确认时核对对端确认序号。 */
                if (resp_cmd == BYLE_CODEC_OTA_DATA_OK)
                {
                    /* 响应至少含四字节时解析确认序号。 */
                    if (resp_len >= 4)
                    {
                        /* 对端返回的小端序确认包序号。 */
                        uint32_t ack_seq = resp_buf[0] | (resp_buf[1] << 8) | (resp_buf[2] << 16) | (resp_buf[3] << 24);

                        /* 对端确认序号与当前序号不同时同步发送位置。 */
                        if (ack_seq != seq)
                        {
                            joyinside_log_warn(TAG, "US673 OTA: ack_seq=%u != seq=%u, adjust", (unsigned)ack_seq, (unsigned)seq);
                            seq = ack_seq;
                        }
                    }
                    ok = true;
                    break;
                }

                /* 对端报告当前包校验失败时重新发送。 */
                if (resp_cmd == BYLE_CODEC_CIAS_OTA_CHECKSUM_ERROR)
                {
                    /* 前三次校验失败时记录重试日志。 */
                    if (retry < 3)
                    {
                        joyinside_log_warn(TAG, "US673 OTA: seq=%u checksum err (retry %d)", (unsigned)seq, retry);
                    }
                    continue;
                }

                /* 对端明确报告升级失败时结束本次尝试。 */
                if (resp_cmd == BYLE_CODEC_CIAS_OTA_FAIL)
                {
                    /* 失败响应包含载荷时输出载荷内容。 */
                    if (resp_len > 0)
                    {
                        joyinside_log_err(TAG,
                                          "US673 OTA: device reported FAIL, payload(%dB): %02x %02x %02x %02x %02x %02x %02x %02x",
                                          resp_len,
                                          resp_buf[0],
                                          resp_buf[1],
                                          resp_buf[2],
                                          resp_buf[3],
                                          resp_buf[4],
                                          resp_buf[5],
                                          resp_buf[6],
                                          resp_buf[7]);
                    }
                    /* 失败响应没有载荷时仅记录失败命令。 */
                    else
                    {
                        joyinside_log_err(TAG, "US673 OTA: device reported FAIL (no payload)");
                    }
                    goto attempt_done;
                }

                /* 前三次收到非预期响应时记录诊断信息。 */
                if (retry < 3)
                {
                    joyinside_log_warn(
                        TAG, "US673 OTA: seq=%u unexpected resp cmd=0x%04X len=%d", (unsigned)seq, resp_cmd, resp_len);
                }
            }

            /* 当前数据包耗尽重试仍未确认时结束本次尝试。 */
            if (!ok)
            {
                joyinside_log_err(TAG, "US673 OTA: seq=%u retry %d times failed", (unsigned)seq, CIAS_OTA_MAX_RETRY);
                goto attempt_done;
            }
            seq++;

            /* 当前已发送数据包对应的完成百分比。 */
            int pct = (int)((uint64_t)seq * 100 / total_pkts);

            /* 进度跨过新的 10% 区间时输出进度。 */
            if (pct / 10 != last_pct / 10)
            {
                last_pct = pct;
                joyinside_log_info(TAG, "US673 OTA: %d%% (%u/%u)", pct, (unsigned)seq, (unsigned)total_pkts);
            }
        }

        /* 全部数据包传输耗时，单位毫秒。 */
        uint32_t elapsed_ms = (uint32_t)((esp_timer_get_time() - t_start) / 1000);
        joyinside_log_info(TAG,
                           "US673 OTA: data sent in %u.%03us (%u pkts)",
                           (unsigned)(elapsed_ms / 1000),
                           (unsigned)(elapsed_ms % 1000),
                           (unsigned)total_pkts);
    }

    /* 提交传输并等待最终确认。 */
    drv_us673_cias_send_raw(BYLE_CODEC_CIAS_OTA_DATA_FINISH, NULL, 0);
    {
        /* 最终确认的响应命令字。 */
        uint16_t resp_cmd;
        /* 最终确认的响应载荷缓冲区。 */
        uint8_t resp_buf[64];
        /* 最终确认的实际载荷长度。 */
        int resp_len = wait_resp(&resp_cmd, resp_buf, sizeof(resp_buf), CIAS_OTA_FINISH_TIMEOUT_MS);

        /* 最终确认超时时结束本次尝试。 */
        if (resp_len < 0)
        {
            joyinside_log_err(TAG, "US673 OTA: DATA_FINISH timeout");
            goto attempt_done;
        }

        /* 对端确认升级成功时记录成功结果。 */
        if (resp_cmd == BYLE_CODEC_CIAS_OTA_SUCCESS)
        {
            joyinside_log_info(TAG, "US673 OTA: success!");
            _g.result = 0;
        }
        /* 对端未确认成功时记录失败命令。 */
        else
        {
            joyinside_log_err(TAG, "US673 OTA: fail, cmd=0x%04X", resp_cmd);
        }
    }

attempt_done:
    /* 本次失败且未满三次尝试时重新升级。 */
    if (_g.result != 0 && attempt < 3)
    {
        joyinside_log_warn(TAG, "US673 OTA: attempt %d/3 failed, retrying", attempt);
        goto retry_attempt;
    }

    /* US673 升级成功时完成 ESP32 侧激活并重启。 */
    if (_g.result == 0)
    {
        /* ESP32 侧待升级状态的完成结果。 */
        esp_err_t complete_err = ESP_FAIL;

        /* i 为完成操作的重试序号；最多重试三次，成功后停止。 */
        for (int i = 0; i < 3 && complete_err != ESP_OK; i++)
        {
            complete_err = joyinside_us673_ota_pending_complete();

            /* 当前完成操作失败时短暂等待后重试。 */
            if (complete_err != ESP_OK)
            {
                vTaskDelay(pdMS_TO_TICKS(100));
            }
        }

        /* 三次完成操作后仍失败时中止 OTA 通道并结束任务。 */
        if (complete_err != ESP_OK)
        {
            joyinside_log_err(TAG, "US673 OTA success but ESP32 activation failed: %s", esp_err_to_name(complete_err));
            _g.running = false;
            drv_us673_ota_abort();
            /* US673 已重启到新固件，恢复编解码与唤醒配置，避免本次上电内语音不可用。 */
            cias_config_after_ready();
            /* 设备继续运行，补发 OTA 结束事件以解除 AI 云重连抑制并补投云连接请求。 */
            app_event_post(APP_EVT_MCU_OTA_END);
            vTaskDeleteWithCaps(NULL);
            return;
        }
        joyinside_log_info(TAG, "US673 OTA success, restart in 3s");
        iot_ota_state_report(NULL, OTA_STATE_SUCCESS, 0, 100);
        vTaskDelay(pdMS_TO_TICKS(3000));
        esp_restart();
        return;
    }

    joyinside_log_err(TAG, "US673 OTA failed 3 times; keep pending for next power-on");

    /* 恢复 ESP32 当前运行分区启动项的结果。 */
    esp_err_t rollback_err;
    while ((rollback_err = joyinside_ota_restore_running_boot()) != ESP_OK)
    {
        joyinside_log_err(TAG, "ESP32 boot rollback failed: %s; retrying", esp_err_to_name(rollback_err));
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_UPDATE_FAILED, 100);
    drv_us673_power_off();
    vTaskDelay(pdMS_TO_TICKS(300));
    drv_us673_power_on();
    vTaskDelay(pdMS_TO_TICKS(1000));
    _g.running = false;
    drv_us673_ota_abort();
    /* US673 已重新上电，重新握手并恢复编解码与唤醒配置。 */
    cias_config_after_ready();
    /* 失败后设备继续运行，补发 OTA 结束事件以解除 AI 云重连抑制并补投云连接请求。 */
    app_event_post(APP_EVT_MCU_OTA_END);
    vTaskDeleteWithCaps(NULL);
}

/**
 * @brief 注册 OTA 响应处理器并恢复未完成的升级。
 * @return 无。
 */
void iot_us673_ota_init(void)
{
    drv_us673_set_ota_frame_handler(iot_us673_ota_on_rx_frame, NULL);

    /* 待恢复固件的字节数。 */
    uint32_t mcu_size = 0;
    /* 查询待恢复升级镜像的结果。 */
    esp_err_t err = joyinside_us673_ota_prepare_resume(&mcu_size);

    /* 找到完整待升级镜像时恢复 US673 OTA。 */
    if (err == ESP_OK)
    {
        joyinside_log_warn(TAG, "US673 OTA pending found, resume from flash (%u bytes)", (unsigned)mcu_size);
        app_event_post(APP_EVT_OTA_START);
        err = iot_us673_ota_start(mcu_size);

        /* 恢复任务启动失败时记录错误。 */
        if (err != ESP_OK)
        {
            joyinside_log_err(TAG, "US673 OTA resume start failed: %s", esp_err_to_name(err));
        }
    }
    /* 查询结果不是“无待升级镜像”时记录检查错误。 */
    else if (err != ESP_ERR_NOT_FOUND)
    {
        joyinside_log_err(TAG, "US673 OTA pending check failed: %s", esp_err_to_name(err));
    }
}

/**
 * @brief 接管 OTA 通道并创建 US673 固件传输任务。
 * @param[in] mcu_size 待传输 US673 固件的字节数。
 * @return 成功返回 ESP_OK；状态冲突、资源不足或通道接管失败时返回对应错误。
 */
esp_err_t iot_us673_ota_start(uint32_t mcu_size)
{
    /* 已有 OTA 任务运行时拒绝重复启动。 */
    if (_g.running)
    {
        joyinside_log_warn(TAG, "US673 OTA already running");
        return ESP_ERR_INVALID_STATE;
    }

    /* 响应队列尚未创建时进行创建。 */
    if (!_resp_queue)
    {
        _resp_queue = xQueueCreate(20, sizeof(ota_resp_msg_t));

        /* 响应队列创建失败时返回内存不足。 */
        if (!_resp_queue)
        {
            joyinside_log_err(TAG, "US673 OTA response queue allocation failed");
            return ESP_ERR_NO_MEM;
        }
    }

    /* 清空上次升级遗留响应时使用的接收对象。 */
    ota_resp_msg_t dummy;
    while (xQueueReceive(_resp_queue, &dummy, 0) == pdPASS)
    {
    }

    _g.running = true;
    _g.mcu_size = mcu_size;
    _g.result = -1;

    /* 驱动 OTA 通道尚未运行时执行通道接管。 */
    if (!drv_us673_is_ota_running())
    {
        /* OTA 通道接管结果。 */
        esp_err_t err = drv_us673_ota_begin();

        /* 通道接管失败时恢复运行标记并返回错误。 */
        if (err != ESP_OK)
        {
            joyinside_log_err(TAG, "US673 OTA channel takeover failed: %s", esp_err_to_name(err));
            _g.running = false;
            return err;
        }
    }

    /* US673 OTA 工作任务的创建参数。 */
    app_task_spec_t spec =
    {
        .name = "us673_ota",
        .fn = us673_ota_task,
        .stack_bytes = APP_TASK_STACK_US673_OTA,
        .priority = APP_TASK_PRIO_US673_OTA,
        .core_id = APP_TASK_CORE_ANY,
        .caps = MALLOC_CAP_INTERNAL,
    };

    /* 工作任务创建失败时释放 OTA 通道。 */
    if (app_task_create(&spec, NULL, NULL) != ESP_OK)
    {
        joyinside_log_err(TAG, "US673 OTA task create failed");
        _g.running = false;
        drv_us673_ota_abort();
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/**
 * @brief 查询 US673 OTA 是否正在运行。
 * @return 正在运行返回 true，否则返回 false。
 */
bool iot_us673_ota_is_running(void)
{
    return _g.running;
}
