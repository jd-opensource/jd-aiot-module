#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "joyinside_log.h"
#include "cias_uart_codec.h"
#include "cias_ota.h"
#include "ota.h"

// ---- CIAS OTA协议命令 ----
#define CIAS_CMD_OTA_START        0x0501
#define CIAS_CMD_OTA_DATA        0x0502
#define CIAS_CMD_OTA_SUCESS      0x0503
#define CIAS_CMD_OTA_FAIL        0x050F
#define CIAS_CMD_OTA_CHECKSUM_ERR 0x0513
#define CIAS_CMD_OTA_DATA_OK     0x0514
#define CIAS_CMD_OTA_DATA_FINISH 0x0515

#define CIAS_OTA_PKT_SIZE        1020    // 每包数据大小: 载荷=seq(4B)+data, 须≤CIAS_MAX_DATA_LEN(1024), 否则被收端按坏帧丢弃
#define CIAS_OTA_MAX_RETRY       100     // 单包最大重试次数
#define CIAS_OTA_RESP_TIMEOUT_MS 5000    // 响应超时
#define CIAS_OTA_FINISH_TIMEOUT_MS 120000 // 完成确认超时

// ---- 全局状态 ----
static struct {
    bool running;
    uint32_t mcu_size;
    const esp_partition_t *mcu_part;
    TaskHandle_t task_handle;
    int result;                  // 0=成功, -1=失败
} _g;

// ---- OTA响应队列(存结构体) ----
typedef struct {
    uint16_t cmd;
    uint16_t len;
    uint8_t data[8];  // OTA响应数据通常只有seq(4B), 最大8B够用
} ota_resp_msg_t;

static QueueHandle_t _resp_queue;

// 由cias_uart_codec.c调用: 收到OTA相关帧时投递到此队列
void cias_ota_on_rx_frame(uint16_t cmd, const uint8_t *data, uint16_t len)
{
    if (!_g.running || !_resp_queue) return;
    if (cmd == CIAS_CMD_OTA_START || cmd == CIAS_CMD_OTA_DATA_OK ||
        cmd == CIAS_CMD_OTA_SUCESS || cmd == CIAS_CMD_OTA_FAIL ||
        cmd == CIAS_CMD_OTA_CHECKSUM_ERR || cmd == CIAS_CMD_OTA_DATA_FINISH) {
        ota_resp_msg_t msg = {0};
        msg.cmd = cmd;
        msg.len = (len > sizeof(msg.data)) ? sizeof(msg.data) : len;
        if (msg.len > 0) memcpy(msg.data, data, msg.len);
        xQueueSend(_resp_queue, &msg, 0);
    }
}

static int wait_resp(uint16_t *cmd, uint8_t *buf, int buf_len, int timeout_ms)
{
    ota_resp_msg_t msg;
    if (xQueueReceive(_resp_queue, &msg, pdMS_TO_TICKS(timeout_ms)) != pdPASS) {
        return -1;  // 超时
    }
    *cmd = msg.cmd;
    int copy = (msg.len < buf_len) ? msg.len : buf_len;
    if (copy > 0) memcpy(buf, msg.data, copy);
    return copy;
}

// ---- US673 OTA主流程 ----
static void us673_ota_task(void *arg)
{
    int attempt = 0;

retry_attempt:
    attempt++;
    if (attempt > 1) {
        joyinside_log_warn("US673 OTA: restart chip before attempt %d/3", attempt);
        cias_us673_power_off();
        vTaskDelay(pdMS_TO_TICKS(300));
        cias_us673_power_on();
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    ota_resp_msg_t stale;
    while (xQueueReceive(_resp_queue, &stale, 0) == pdPASS) {}

    joyinside_log_info("US673 OTA: attempt %d/3, mcu_size=%u", attempt, _g.mcu_size);
    _g.result = -1;

    // 查找us673_ota分区
    _g.mcu_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "us673_ota");
    if (!_g.mcu_part) {
        joyinside_log_err("US673 OTA: us673_ota partition not found");
        goto attempt_done;
    }

    // 1. 发送CMD_OTA_START + firmware_size
    {
        uint8_t payload[4];
        payload[0] = _g.mcu_size & 0xFF;
        payload[1] = (_g.mcu_size >> 8) & 0xFF;
        payload[2] = (_g.mcu_size >> 16) & 0xFF;
        payload[3] = (_g.mcu_size >> 24) & 0xFF;
        cias_message_send(CIAS_CMD_OTA_START, DEF_FILL, 4, payload);
    }

    // 等待设备确认OTA_START
    {
        uint16_t resp_cmd;
        uint8_t resp_buf[64];
        int resp_len = wait_resp(&resp_cmd, resp_buf, sizeof(resp_buf), CIAS_OTA_RESP_TIMEOUT_MS);
        if (resp_len < 0) {
            joyinside_log_err("US673 OTA: OTA_START timeout");
            goto attempt_done;
        }
        if (resp_cmd != CIAS_CMD_OTA_START) {
            joyinside_log_err("US673 OTA: OTA_START rejected, cmd=0x%04X", resp_cmd);
            goto attempt_done;
        }
        // 打印OTA_START确认的payload(可能含设备期望的firmware_size等信息)
        if (resp_len > 0) {
            joyinside_log_info("US673 OTA: OTA_START resp payload(%dB): %02x %02x %02x %02x %02x %02x %02x %02x",
                resp_len, resp_buf[0], resp_buf[1], resp_buf[2], resp_buf[3],
                resp_buf[4], resp_buf[5], resp_buf[6], resp_buf[7]);
        }
        joyinside_log_info("US673 OTA: device confirmed OTA_START");
    }

    // 2. 分包发送CMD_OTA_DATA
    {
        uint32_t total_pkts = (_g.mcu_size + CIAS_OTA_PKT_SIZE - 1) / CIAS_OTA_PKT_SIZE;
        uint32_t seq = 0;
        int last_pct = -1;  // 进度每跨过10%打印一次, 减少串口刷屏
        int64_t t_start = esp_timer_get_time();  // 统计数据传输耗时
        static uint8_t pkt_buf[4 + CIAS_OTA_PKT_SIZE];  // seq(4) + data, static避免栈溢出
        static uint8_t read_buf[CIAS_OTA_PKT_SIZE];

        joyinside_log_info("US673 OTA: start sending data, total_pkts=%u, mcu_size=%u", total_pkts, _g.mcu_size);
        // 读取首包并打印前16字节, 用于校验flash数据正确性
        {
            uint8_t verify_buf[16];
            esp_partition_read(_g.mcu_part, 0, verify_buf, sizeof(verify_buf));
            joyinside_log_info("US673 OTA: first 16B from flash: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",
                verify_buf[0], verify_buf[1], verify_buf[2], verify_buf[3],
                verify_buf[4], verify_buf[5], verify_buf[6], verify_buf[7],
                verify_buf[8], verify_buf[9], verify_buf[10], verify_buf[11],
                verify_buf[12], verify_buf[13], verify_buf[14], verify_buf[15]);
        }
        while (seq < total_pkts) {
            // 从flash分区读取固件数据
            uint32_t read_offset = seq * CIAS_OTA_PKT_SIZE;
            int read_len = CIAS_OTA_PKT_SIZE;
            if (read_offset + read_len > _g.mcu_size) {
                read_len = _g.mcu_size - read_offset;
            }
            // esp_partition_read要求4字节对齐的长度, 最后一包向上取整
            int aligned_read_len = (read_len + 3) & ~3;
            if (aligned_read_len > CIAS_OTA_PKT_SIZE) aligned_read_len = CIAS_OTA_PKT_SIZE;
            esp_err_t err = esp_partition_read(_g.mcu_part, read_offset, read_buf, aligned_read_len);
            if (err != ESP_OK) {
                joyinside_log_err("US673 OTA: read partition fail at offset=%u len=%d", read_offset, read_len);
                goto attempt_done;
            }

            // 构建payload: seq(4B, 小端) + data
            pkt_buf[0] = seq & 0xFF;
            pkt_buf[1] = (seq >> 8) & 0xFF;
            pkt_buf[2] = (seq >> 16) & 0xFF;
            pkt_buf[3] = (seq >> 24) & 0xFF;
            memcpy(pkt_buf + 4, read_buf, read_len);

            bool ok = false;
            for (int retry = 0; retry < CIAS_OTA_MAX_RETRY; retry++) {
                cias_message_send(CIAS_CMD_OTA_DATA, DEF_FILL, 4 + read_len, pkt_buf);

                uint16_t resp_cmd;
                uint8_t resp_buf[64];
                int resp_len = wait_resp(&resp_cmd, resp_buf, sizeof(resp_buf), CIAS_OTA_RESP_TIMEOUT_MS);
                if (resp_len < 0) {
                    if (retry < 3 || (retry % 20) == 0)
                        joyinside_log_warn("US673 OTA: seq=%u no resp (retry %d)", seq, retry);
                    continue;  // 超时, 重试
                }
                if (resp_cmd == CIAS_CMD_OTA_DATA_OK) {
                    // 检查确认的seq
                    if (resp_len >= 4) {
                        uint32_t ack_seq = resp_buf[0] | (resp_buf[1] << 8) | (resp_buf[2] << 16) | (resp_buf[3] << 24);
                        if (ack_seq != seq) {
                            joyinside_log_warn("US673 OTA: ack_seq=%u != seq=%u, adjust", ack_seq, seq);
                            seq = ack_seq;
                        }
                    }
                    ok = true;
                    break;
                }
                if (resp_cmd == CIAS_CMD_OTA_CHECKSUM_ERR) {
                    if (retry < 3) joyinside_log_warn("US673 OTA: seq=%u checksum err (retry %d)", seq, retry);
                    continue;  // 校验错, 重试
                }
                if (resp_cmd == CIAS_CMD_OTA_FAIL) {
                    if (resp_len > 0) {
                        joyinside_log_err("US673 OTA: device reported FAIL, payload(%dB): %02x %02x %02x %02x %02x %02x %02x %02x",
                            resp_len, resp_buf[0], resp_buf[1], resp_buf[2], resp_buf[3],
                            resp_buf[4], resp_buf[5], resp_buf[6], resp_buf[7]);
                    } else {
                        joyinside_log_err("US673 OTA: device reported FAIL (no payload)");
                    }
                    goto attempt_done;
                }
                // 非预期响应: 记录US673实际回了什么, 便于定位其OTA状态机
                if (retry < 3)
                    joyinside_log_warn("US673 OTA: seq=%u unexpected resp cmd=0x%04X len=%d", seq, resp_cmd, resp_len);
            }
            if (!ok) {
                joyinside_log_err("US673 OTA: seq=%u retry %d times failed", seq, CIAS_OTA_MAX_RETRY);
                goto attempt_done;
            }
            seq++;

            // 每跨过10%打印一条进度日志
            int pct = (int)((uint64_t)seq * 100 / total_pkts);
            if (pct / 10 != last_pct / 10) {
                last_pct = pct;
                joyinside_log_info("US673 OTA: %d%% (%u/%u)", pct, seq, total_pkts);
            }
        }

        // 统计本次数据传输耗时
        uint32_t elapsed_ms = (uint32_t)((esp_timer_get_time() - t_start) / 1000);
        joyinside_log_info("US673 OTA: data sent in %u.%03us (%u pkts)",
            elapsed_ms / 1000, elapsed_ms % 1000, total_pkts);
    }

    // 3. 发送CMD_OTA_DATA_FINISH
    cias_message_send(CIAS_CMD_OTA_DATA_FINISH, DEF_FILL, 0, NULL);
    {
        uint16_t resp_cmd;
        uint8_t resp_buf[64];
        int resp_len = wait_resp(&resp_cmd, resp_buf, sizeof(resp_buf), CIAS_OTA_FINISH_TIMEOUT_MS);
        if (resp_len < 0) {
            joyinside_log_err("US673 OTA: DATA_FINISH timeout");
            goto attempt_done;
        }
        if (resp_cmd == CIAS_CMD_OTA_SUCESS) {
            joyinside_log_info("US673 OTA: success!");
            _g.result = 0;
        } else {
            joyinside_log_err("US673 OTA: fail, cmd=0x%04X", resp_cmd);
        }
    }

attempt_done:
    if (_g.result != 0 && attempt < 3) {
        joyinside_log_warn("US673 OTA: attempt %d/3 failed, retrying", attempt);
        goto retry_attempt;
    }

    if (_g.result == 0) {
        esp_err_t complete_err = ESP_FAIL;
        for (int i = 0; i < 3 && complete_err != ESP_OK; i++) {
            complete_err = ota_us673_pending_complete();
            if (complete_err != ESP_OK) vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (complete_err != ESP_OK) {
            joyinside_log_err("US673 OTA success but ESP32 activation failed: %s", esp_err_to_name(complete_err));
            ota_us673_report_result(false);
            _g.running = false;
            _g.task_handle = NULL;
            vTaskDelete(NULL);
            return;
        }
        ota_us673_report_result(true);
        joyinside_log_info("US673 OTA success, restart in 3s");
        vTaskDelay(pdMS_TO_TICKS(3000));
        esp_restart();
        return;
    }

    joyinside_log_err("US673 OTA failed 3 times; keep pending for next power-on");
    esp_err_t rollback_err = ESP_FAIL;
    for (int i = 0; i < 3 && rollback_err != ESP_OK; i++) {
        rollback_err = ota_restore_running_boot();
        if (rollback_err != ESP_OK) vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (rollback_err != ESP_OK) {
        joyinside_log_err("ESP32 boot rollback failed: %s", esp_err_to_name(rollback_err));
    }
    ota_us673_report_result(false);
    cias_us673_power_off();
    vTaskDelay(pdMS_TO_TICKS(300));
    cias_us673_power_on();
    vTaskDelay(pdMS_TO_TICKS(1000));
    _g.running = false;
    _g.task_handle = NULL;
    vTaskDelete(NULL);
}

esp_err_t us673_ota_start(uint32_t mcu_size)
{
    if (_g.running) {
        joyinside_log_warn("US673 OTA already running");
        return ESP_ERR_INVALID_STATE;
    }
    if (!_resp_queue) {
        _resp_queue = xQueueCreate(20, sizeof(ota_resp_msg_t));
        if (!_resp_queue) return ESP_ERR_NO_MEM;
    }
    ota_resp_msg_t dummy;
    while (xQueueReceive(_resp_queue, &dummy, 0) == pdPASS) {}

    _g.running = true;
    _g.mcu_size = mcu_size;
    _g.result = -1;
    TaskHandle_t handle = NULL;
    BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        us673_ota_task, "us673_ota", 6 * 1024, NULL, 4, &handle,
        tskNO_AFFINITY, MALLOC_CAP_INTERNAL);
    if (created != pdPASS) {
        _g.running = false;
        return ESP_ERR_NO_MEM;
    }
    _g.task_handle = handle;
    return ESP_OK;
}

bool us673_ota_resume_pending(void)
{
    uint32_t mcu_size = 0;
    esp_err_t err = ota_us673_prepare_resume(&mcu_size);
    if (err == ESP_ERR_NOT_FOUND) return false;
    if (err != ESP_OK) {
        joyinside_log_err("US673 OTA pending check failed: %s", esp_err_to_name(err));
        return false;
    }
    joyinside_log_warn("US673 OTA pending found, resume from flash (%u bytes)", mcu_size);
    err = us673_ota_start(mcu_size);
    if (err != ESP_OK) {
        joyinside_log_err("US673 OTA resume start failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

bool us673_ota_is_running(void)
{
    return _g.running;
}

// 0x05xx 段统一归OTA处理(帧码定义见本文件顶部 CIAS_CMD_OTA_*)
bool cias_ota_owns_frame(uint16_t cmd)
{
    return (cmd & 0xFF00) == (CIAS_CMD_OTA_START & 0xFF00);
}

// OTA数据帧/数据应答帧是高频帧, OTA期间跳过日志避免刷屏
bool cias_ota_is_progress_frame(uint16_t cmd)
{
    return cmd == CIAS_CMD_OTA_DATA || cmd == CIAS_CMD_OTA_DATA_OK;
}