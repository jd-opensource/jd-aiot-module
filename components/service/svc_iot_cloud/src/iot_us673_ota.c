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

static const char *TAG = "iot_us673_ota";

/* CIAS OTA 协议命令（0x05xx 范围，与 US673 的线协议约定）。 */
#define CIAS_CMD_OTA_START         0x0501
#define CIAS_CMD_OTA_DATA          0x0502
#define CIAS_CMD_OTA_SUCESS        0x0503
#define CIAS_CMD_OTA_FAIL          0x050F
#define CIAS_CMD_OTA_CHECKSUM_ERR  0x0513
#define CIAS_CMD_OTA_DATA_OK       0x0514
#define CIAS_CMD_OTA_DATA_FINISH   0x0515

/* 载荷由 seq（4 字节）和数据组成，须符合 CIAS 线协议上限（DRV_US673_FEED_MAX_LEN = 1024）。 */
#define CIAS_OTA_PKT_SIZE          1020
#define CIAS_OTA_MAX_RETRY         100      /* 单包重试次数 */
#define CIAS_OTA_RESP_TIMEOUT_MS   5000     /* 单帧响应超时 */
#define CIAS_OTA_FINISH_TIMEOUT_MS 120000   /* 最终提交确认超时 */

static struct {
    bool running;
    uint32_t mcu_size;
    const esp_partition_t *mcu_part;
    TaskHandle_t task_handle;
    int result;                  /* 0 表示成功，-1 表示失败 */
} _g;

/* OTA 响应队列：US673 应答最多携带 seq（4 字节）。 */
typedef struct {
    uint16_t cmd;
    uint16_t len;
    uint8_t data[8];
} ota_resp_msg_t;

static QueueHandle_t _resp_queue;

/* 注册到 drv_us673，在 RX 任务上下文中将 OTA 应答送入 wait_resp 队列。 */
static void iot_us673_ota_on_rx_frame(uint16_t cmd, const uint8_t *data, uint16_t len, void *ctx)
{
    /* 过滤 OTA 应答并投递到响应队列。 */
    (void)ctx;
    if (!_g.running || !_resp_queue) {
        return;
    }
    if (cmd == CIAS_CMD_OTA_START || cmd == CIAS_CMD_OTA_DATA_OK ||
        cmd == CIAS_CMD_OTA_SUCESS || cmd == CIAS_CMD_OTA_FAIL ||
        cmd == CIAS_CMD_OTA_CHECKSUM_ERR || cmd == CIAS_CMD_OTA_DATA_FINISH) {
        ota_resp_msg_t msg = {0};
        msg.cmd = cmd;
        msg.len = (len > sizeof(msg.data)) ? sizeof(msg.data) : len;
        if (msg.len > 0 && data) {
            memcpy(msg.data, data, msg.len);
        }
        xQueueSend(_resp_queue, &msg, 0);
    }
}

static int wait_resp(uint16_t *cmd, uint8_t *buf, int buf_len, int timeout_ms)
{
    /* 限时等待响应并复制有效载荷。 */
    ota_resp_msg_t msg;
    if (xQueueReceive(_resp_queue, &msg, pdMS_TO_TICKS(timeout_ms)) != pdPASS) {
        return -1;   /* 等待超时 */
    }
    *cmd = msg.cmd;
    int copy = (msg.len < buf_len) ? msg.len : buf_len;
    if (copy > 0) {
        memcpy(buf, msg.data, copy);
    }
    return copy;
}

static void us673_ota_task(void *arg)
{
    /* 定位升级分区并初始化传输状态。 */
    (void)arg;

    int attempt = 0;

retry_attempt:
    attempt++;
    if (attempt > 1) {
        joyinside_log_warn(TAG, "US673 OTA: restart chip before attempt %d/3", attempt);
        drv_us673_power_off();
        vTaskDelay(pdMS_TO_TICKS(300));
        drv_us673_power_on();
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    ota_resp_msg_t stale;
    while (xQueueReceive(_resp_queue, &stale, 0) == pdPASS) {
    }

    joyinside_log_info(TAG, "US673 OTA: attempt %d/3, mcu_size=%u", attempt, (unsigned)_g.mcu_size);
    _g.result = -1;

    _g.mcu_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "us673_ota");
    if (!_g.mcu_part) {
        joyinside_log_err(TAG, "US673 OTA: us673_ota partition not found");
        goto attempt_done;
    }

    /* 发送固件大小并确认升级握手。 */
    {
        uint8_t payload[4];
        payload[0] = _g.mcu_size & 0xFF;
        payload[1] = (_g.mcu_size >> 8) & 0xFF;
        payload[2] = (_g.mcu_size >> 16) & 0xFF;
        payload[3] = (_g.mcu_size >> 24) & 0xFF;
        drv_us673_cias_send_raw(CIAS_CMD_OTA_START, payload, 4);
    }

    {
        uint16_t resp_cmd;
        uint8_t resp_buf[64];
        int resp_len = wait_resp(&resp_cmd, resp_buf, sizeof(resp_buf), CIAS_OTA_RESP_TIMEOUT_MS);
        if (resp_len < 0) {
            joyinside_log_err(TAG, "US673 OTA: OTA_START timeout");
            goto attempt_done;
        }
        if (resp_cmd != CIAS_CMD_OTA_START) {
            joyinside_log_err(TAG, "US673 OTA: OTA_START rejected, cmd=0x%04X", resp_cmd);
            goto attempt_done;
        }
        if (resp_len > 0) {
            joyinside_log_info(TAG, "US673 OTA: OTA_START resp payload(%dB): %02x %02x %02x %02x %02x %02x %02x %02x",
                resp_len, resp_buf[0], resp_buf[1], resp_buf[2], resp_buf[3],
                resp_buf[4], resp_buf[5], resp_buf[6], resp_buf[7]);
        }
        joyinside_log_info(TAG, "US673 OTA: device confirmed OTA_START");
    }

    /* 分包读取固件，逐包发送并校验应答。 */
    {
        uint32_t total_pkts = (_g.mcu_size + CIAS_OTA_PKT_SIZE - 1) / CIAS_OTA_PKT_SIZE;
        uint32_t seq = 0;
        int last_pct = -1;
        int64_t t_start = esp_timer_get_time();
        static uint8_t pkt_buf[4 + CIAS_OTA_PKT_SIZE];   /* 静态分配，避免占用任务栈 */
        static uint8_t read_buf[CIAS_OTA_PKT_SIZE];

        joyinside_log_info(TAG, "US673 OTA: start sending data, total_pkts=%u, mcu_size=%u",
            (unsigned)total_pkts, (unsigned)_g.mcu_size);
        {
            uint8_t verify_buf[16];
            esp_partition_read(_g.mcu_part, 0, verify_buf, sizeof(verify_buf));
            joyinside_log_info(TAG, "US673 OTA: first 16B from flash: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",
                verify_buf[0], verify_buf[1], verify_buf[2], verify_buf[3],
                verify_buf[4], verify_buf[5], verify_buf[6], verify_buf[7],
                verify_buf[8], verify_buf[9], verify_buf[10], verify_buf[11],
                verify_buf[12], verify_buf[13], verify_buf[14], verify_buf[15]);
        }
        while (seq < total_pkts) {
            uint32_t read_offset = seq * CIAS_OTA_PKT_SIZE;
            int read_len = CIAS_OTA_PKT_SIZE;
            if (read_offset + read_len > _g.mcu_size) {
                read_len = _g.mcu_size - read_offset;
            }
            /* 末包读取长度按四字节对齐。 */
            int aligned_read_len = (read_len + 3) & ~3;
            if (aligned_read_len > CIAS_OTA_PKT_SIZE) {
                aligned_read_len = CIAS_OTA_PKT_SIZE;
            }
            esp_err_t err = esp_partition_read(_g.mcu_part, read_offset, read_buf, aligned_read_len);
            if (err != ESP_OK) {
                joyinside_log_err(TAG, "US673 OTA: read partition fail at offset=%u len=%d", (unsigned)read_offset, read_len);
                goto attempt_done;
            }

            pkt_buf[0] = seq & 0xFF;
            pkt_buf[1] = (seq >> 8) & 0xFF;
            pkt_buf[2] = (seq >> 16) & 0xFF;
            pkt_buf[3] = (seq >> 24) & 0xFF;
            memcpy(pkt_buf + 4, read_buf, read_len);

            bool ok = false;
            for (int retry = 0; retry < CIAS_OTA_MAX_RETRY; retry++) {
                drv_us673_cias_send_raw(CIAS_CMD_OTA_DATA, pkt_buf, (uint16_t)(4 + read_len));

                uint16_t resp_cmd;
                uint8_t resp_buf[64];
                int resp_len = wait_resp(&resp_cmd, resp_buf, sizeof(resp_buf), CIAS_OTA_RESP_TIMEOUT_MS);
                if (resp_len < 0) {
                    if (retry < 3 || (retry % 20) == 0) {
                        joyinside_log_warn(TAG, "US673 OTA: seq=%u no resp (retry %d)", (unsigned)seq, retry);
                    }
                    continue;   /* 超时重试 */
                }
                if (resp_cmd == CIAS_CMD_OTA_DATA_OK) {
                    if (resp_len >= 4) {
                        uint32_t ack_seq = resp_buf[0] | (resp_buf[1] << 8) | (resp_buf[2] << 16) | (resp_buf[3] << 24);
                        if (ack_seq != seq) {
                            joyinside_log_warn(TAG, "US673 OTA: ack_seq=%u != seq=%u, adjust", (unsigned)ack_seq, (unsigned)seq);
                            seq = ack_seq;
                        }
                    }
                    ok = true;
                    break;
                }
                if (resp_cmd == CIAS_CMD_OTA_CHECKSUM_ERR) {
                    if (retry < 3) {
                        joyinside_log_warn(TAG, "US673 OTA: seq=%u checksum err (retry %d)", (unsigned)seq, retry);
                    }
                    continue;   /* 校验失败重试 */
                }
                if (resp_cmd == CIAS_CMD_OTA_FAIL) {
                    if (resp_len > 0) {
                        joyinside_log_err(TAG, "US673 OTA: device reported FAIL, payload(%dB): %02x %02x %02x %02x %02x %02x %02x %02x",
                            resp_len, resp_buf[0], resp_buf[1], resp_buf[2], resp_buf[3],
                            resp_buf[4], resp_buf[5], resp_buf[6], resp_buf[7]);
                    } else {
                        joyinside_log_err(TAG, "US673 OTA: device reported FAIL (no payload)");
                    }
                    goto attempt_done;
                }
                if (retry < 3) {
                    joyinside_log_warn(TAG, "US673 OTA: seq=%u unexpected resp cmd=0x%04X len=%d", (unsigned)seq, resp_cmd, resp_len);
                }
            }
            if (!ok) {
                joyinside_log_err(TAG, "US673 OTA: seq=%u retry %d times failed", (unsigned)seq, CIAS_OTA_MAX_RETRY);
                goto attempt_done;
            }
            seq++;

            int pct = (int)((uint64_t)seq * 100 / total_pkts);
            if (pct / 10 != last_pct / 10) {
                last_pct = pct;
                joyinside_log_info(TAG, "US673 OTA: %d%% (%u/%u)", pct, (unsigned)seq, (unsigned)total_pkts);
            }
        }

        uint32_t elapsed_ms = (uint32_t)((esp_timer_get_time() - t_start) / 1000);
        joyinside_log_info(TAG, "US673 OTA: data sent in %u.%03us (%u pkts)",
            (unsigned)(elapsed_ms / 1000), (unsigned)(elapsed_ms % 1000), (unsigned)total_pkts);
    }

    /* 提交传输并等待最终确认。 */
    drv_us673_cias_send_raw(CIAS_CMD_OTA_DATA_FINISH, NULL, 0);
    {
        uint16_t resp_cmd;
        uint8_t resp_buf[64];
        int resp_len = wait_resp(&resp_cmd, resp_buf, sizeof(resp_buf), CIAS_OTA_FINISH_TIMEOUT_MS);
        if (resp_len < 0) {
            joyinside_log_err(TAG, "US673 OTA: DATA_FINISH timeout");
            goto attempt_done;
        }
        if (resp_cmd == CIAS_CMD_OTA_SUCESS) {
            joyinside_log_info(TAG, "US673 OTA: success!");
            _g.result = 0;
        } else {
            joyinside_log_err(TAG, "US673 OTA: fail, cmd=0x%04X", resp_cmd);
        }
    }

attempt_done:
    if (_g.result != 0 && attempt < 3) {
        joyinside_log_warn(TAG, "US673 OTA: attempt %d/3 failed, retrying", attempt);
        goto retry_attempt;
    }

    if (_g.result == 0) {
        esp_err_t complete_err = ESP_FAIL;
        for (int i = 0; i < 3 && complete_err != ESP_OK; i++) {
            complete_err = joyinside_us673_ota_pending_complete();
            if (complete_err != ESP_OK) {
                vTaskDelay(pdMS_TO_TICKS(100));
            }
        }
        if (complete_err != ESP_OK) {
            joyinside_log_err(TAG, "US673 OTA success but ESP32 activation failed: %s", esp_err_to_name(complete_err));
            _g.running = false;
            _g.task_handle = NULL;
            drv_us673_ota_abort();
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
    esp_err_t rollback_err;
    while ((rollback_err = joyinside_ota_restore_running_boot()) != ESP_OK) {
        joyinside_log_err(TAG, "ESP32 boot rollback failed: %s; retrying", esp_err_to_name(rollback_err));
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_UPDATE_FAILED, 100);
    drv_us673_power_off();
    vTaskDelay(pdMS_TO_TICKS(300));
    drv_us673_power_on();
    vTaskDelay(pdMS_TO_TICKS(1000));
    _g.running = false;
    _g.task_handle = NULL;
    drv_us673_ota_abort();
    vTaskDeleteWithCaps(NULL);
}

void iot_us673_ota_init(void)
{
    /* 注册响应处理后检查上次断电遗留的完整镜像。 */
    drv_us673_set_ota_frame_handler(iot_us673_ota_on_rx_frame, NULL);

    uint32_t mcu_size = 0;
    esp_err_t err = joyinside_us673_ota_prepare_resume(&mcu_size);
    if (err == ESP_OK) {
        joyinside_log_warn(TAG, "US673 OTA pending found, resume from flash (%u bytes)", (unsigned)mcu_size);
        app_event_post(APP_EVT_OTA_START);
        err = iot_us673_ota_start(mcu_size);
        if (err != ESP_OK) {
            joyinside_log_err(TAG, "US673 OTA resume start failed: %s", esp_err_to_name(err));
        }
    } else if (err != ESP_ERR_NOT_FOUND) {
        joyinside_log_err(TAG, "US673 OTA pending check failed: %s", esp_err_to_name(err));
    }
}

esp_err_t iot_us673_ota_start(uint32_t mcu_size)
{
    /* 检查运行状态并准备响应队列。 */
    if (_g.running) {
        joyinside_log_warn(TAG, "US673 OTA already running");
        return ESP_ERR_INVALID_STATE;
    }
    if (!_resp_queue) {
        _resp_queue = xQueueCreate(20, sizeof(ota_resp_msg_t));
        if (!_resp_queue) {
            joyinside_log_err(TAG, "US673 OTA response queue allocation failed");
            return ESP_ERR_NO_MEM;
        }
    }
    /* 清空上次升级遗留的响应。 */
    ota_resp_msg_t dummy;
    while (xQueueReceive(_resp_queue, &dummy, 0) == pdPASS) {
    }

    /* 接管 OTA 通道并启动传输任务。 */
    _g.running = true;
    _g.mcu_size = mcu_size;
    _g.result = -1;
    if (!drv_us673_is_ota_running()) {
        esp_err_t err = drv_us673_ota_begin();
        if (err != ESP_OK) {
            joyinside_log_err(TAG, "US673 OTA channel takeover failed: %s", esp_err_to_name(err));
            _g.running = false;
            return err;
        }
    }

    app_task_spec_t spec = {
        .name        = "us673_ota",
        .fn          = us673_ota_task,
        .stack_bytes = APP_TASK_STACK_US673_OTA,
        .priority    = APP_TASK_PRIO_US673_OTA,
        .core_id     = APP_TASK_CORE_ANY,
        .caps        = MALLOC_CAP_INTERNAL,
    };
    if (app_task_create(&spec, NULL, &_g.task_handle) != ESP_OK) {
        joyinside_log_err(TAG, "US673 OTA task create failed");
        _g.running = false;
        drv_us673_ota_abort();
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool iot_us673_ota_is_running(void)
{
    /* 返回 US673 OTA 运行状态。 */
    return _g.running;
}
