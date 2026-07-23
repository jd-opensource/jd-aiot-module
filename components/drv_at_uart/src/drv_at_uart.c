#include "drv_at_uart.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"

#include "esp_log.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"

#include "app_mem.h"
#include "app_task.h"
#include "app_task_prio.h"

#define AT_UART_NUM             UART_NUM_1
#define AT_UART_BAUD            115200
#define AT_UART_RX_BUF_SIZE     1024
#define AT_UART_TX_BUF_SIZE     1024
#define AT_UART_TX_PIN          GPIO_NUM_11
#define AT_UART_RX_PIN          GPIO_NUM_12

#define AT_PACKET_BUFFER_SIZE   1024
#define AT_MIN_PACKET_SIZE      9
#define AT_HEADER_0             0x41   /* 'A' */
#define AT_HEADER_1             0x54   /* 'T' */
#define AT_PROTOCOL_HEADER      0x4154
#define AT_PROTOCOL_VERSION     0x0001
#define AT_TX_QUEUE_LEN         10
#define AT_USJ_RX_BUF_SIZE      2048   /* USB-JTAG driver RX buffer */
#define AT_USJ_STALE_TICKS      75     /* ~1.5s of no bytes -> flush partial frame */

static const char *TAG = "drv_at_uart";

typedef struct {
    uint8_t  buffer[AT_PACKET_BUFFER_SIZE];
    uint16_t write_pos;
    uint16_t read_pos;
    uint16_t data_len;
} packet_buffer_t;

typedef struct {
    uint16_t         action_id;
    uint16_t         rsp_action_id;
    uint8_t          payload[AT_UART_PAYLOAD_MAX];
    uint16_t         payload_len;
    uint32_t         timeout_ms;
    at_uart_rsp_cb_t rsp_cb;
    void            *user_data;
} at_uart_cmd_t;

static struct {
    bool               running;
    packet_buffer_t    rx_buffer;
    packet_buffer_t    usj_buffer;
    bool               usj_installed;
    QueueHandle_t      tx_queue;
    at_uart_cmd_t      current_cmd;
    bool               waiting_rsp;
    at_uart_async_cb_t async_cb;
    void              *async_ctx;
    TaskHandle_t       send_task;
    SemaphoreHandle_t  rsp_lock;
} s_g;

static uint8_t at_checksum(const uint8_t *data, uint16_t length)
{
    uint8_t sum = 0;
    for (int i = 0; i < length; i++) {
        sum += data[i];
    }
    return sum & 0xFF;
}

/* ── request/response bookkeeping (rsp_lock protects waiting_rsp/current_cmd) ─ */

static bool claim_pending_rsp(uint16_t action_id, at_uart_cmd_t *cmd_out)
{
    bool claimed = false;
    xSemaphoreTake(s_g.rsp_lock, portMAX_DELAY);
    if (s_g.waiting_rsp && action_id == s_g.current_cmd.rsp_action_id) {
        if (cmd_out) {
            *cmd_out = s_g.current_cmd;
        }
        s_g.waiting_rsp = false;
        s_g.current_cmd.rsp_cb = NULL;
        s_g.current_cmd.user_data = NULL;
        claimed = true;
    }
    xSemaphoreGive(s_g.rsp_lock);
    return claimed;
}

static bool timeout_claim_rsp(at_uart_cmd_t *cmd_out)
{
    bool claimed = false;
    xSemaphoreTake(s_g.rsp_lock, portMAX_DELAY);
    if (s_g.waiting_rsp) {
        if (cmd_out) {
            *cmd_out = s_g.current_cmd;
        }
        s_g.waiting_rsp = false;
        s_g.current_cmd.rsp_cb = NULL;
        s_g.current_cmd.user_data = NULL;
        claimed = true;
    }
    xSemaphoreGive(s_g.rsp_lock);
    return claimed;
}

static bool at_send_frame(const at_uart_cmd_t *cmd)
{
    uint8_t frame[AT_UART_PAYLOAD_MAX + 16] = {0};
    int idx = 0;
    frame[idx++] = AT_HEADER_0;
    frame[idx++] = AT_HEADER_1;
    frame[idx++] = AT_PROTOCOL_VERSION >> 8;
    frame[idx++] = AT_PROTOCOL_VERSION & 0xFF;
    frame[idx++] = cmd->action_id >> 8;
    frame[idx++] = cmd->action_id & 0xFF;
    frame[idx++] = cmd->payload_len >> 8;
    frame[idx++] = cmd->payload_len & 0xFF;
    if (cmd->payload_len != 0) {
        memcpy(&frame[idx], cmd->payload, cmd->payload_len);
        idx += cmd->payload_len;
    }
    uint8_t checksum = at_checksum(frame, idx);
    frame[idx++] = checksum;
    uart_write_bytes(AT_UART_NUM, frame, idx);
    /* Mirror the reply onto USB-JTAG too, so a single USB cable sees responses
       without a UART1 adapter attached. */
    if (s_g.usj_installed) {
        usb_serial_jtag_write_bytes(frame, idx, pdMS_TO_TICKS(100));
    }
    return true;
}

/* ── RX ring buffer ──────────────────────────────────────────────────────── */

static void buffer_init(packet_buffer_t *buf)
{
    memset(buf, 0, sizeof(packet_buffer_t));
}

static uint16_t buffer_available_space(packet_buffer_t *buf)
{
    return AT_PACKET_BUFFER_SIZE - buf->data_len;
}

static void buffer_append(packet_buffer_t *buf, const uint8_t *data, uint16_t len)
{
    if (len == 0) {
        return;
    }
    uint16_t available = buffer_available_space(buf);
    if (len > available) {
        ESP_LOGW(TAG, "RX buffer overflow, dropping %d bytes", len - available);
        len = available;
    }
    for (uint16_t i = 0; i < len; i++) {
        buf->buffer[buf->write_pos] = data[i];
        buf->write_pos = (buf->write_pos + 1) % AT_PACKET_BUFFER_SIZE;
        buf->data_len++;
    }
}

static uint16_t buffer_peek(packet_buffer_t *buf, uint8_t *data, uint16_t max_len)
{
    uint16_t to_read = (max_len < buf->data_len) ? max_len : buf->data_len;
    uint16_t pos = buf->read_pos;
    for (uint16_t i = 0; i < to_read; i++) {
        data[i] = buf->buffer[pos];
        pos = (pos + 1) % AT_PACKET_BUFFER_SIZE;
    }
    return to_read;
}

static void buffer_consume(packet_buffer_t *buf, uint16_t len)
{
    if (len > buf->data_len) {
        len = buf->data_len;
    }
    buf->read_pos = (buf->read_pos + len) % AT_PACKET_BUFFER_SIZE;
    buf->data_len -= len;
}

static int find_complete_packet(packet_buffer_t *buf, uint16_t *packet_len)
{
    uint16_t available = buf->data_len;
    if (available < AT_MIN_PACKET_SIZE) {
        return -1;
    }
    for (uint16_t i = 0; i <= available - AT_MIN_PACKET_SIZE; i++) {
        uint16_t peek_pos = (buf->read_pos + i) % AT_PACKET_BUFFER_SIZE;
        uint8_t h0 = buf->buffer[peek_pos];
        uint8_t h1 = buf->buffer[(peek_pos + 1) % AT_PACKET_BUFFER_SIZE];
        if (h0 != AT_HEADER_0 || h1 != AT_HEADER_1) {
            continue;
        }
        if (available - i < 8) {
            return -1;
        }
        uint8_t v0 = buf->buffer[(peek_pos + 2) % AT_PACKET_BUFFER_SIZE];
        uint8_t v1 = buf->buffer[(peek_pos + 3) % AT_PACKET_BUFFER_SIZE];
        if (v0 != 0x00 || v1 != 0x01) {
            buffer_consume(buf, i + 2);
            ESP_LOGW(TAG, "Discarded %d bytes: bad version", i + 2);
            return -1;
        }
        uint16_t len_pos = (peek_pos + 6) % AT_PACKET_BUFFER_SIZE;
        uint16_t payload_len = (buf->buffer[len_pos] << 8) |
                               buf->buffer[(len_pos + 1) % AT_PACKET_BUFFER_SIZE];
        uint16_t total = 9 + payload_len;
        if (total > AT_PACKET_BUFFER_SIZE) {
            buffer_consume(buf, 9);
            ESP_LOGW(TAG, "Discarded oversize packet claim (len=%d)", payload_len);
            continue;
        }
        if (available - i >= total) {
            if (i > 0) {
                buffer_consume(buf, i);
            }
            *packet_len = total;
            return 0;
        }
        return -1;   /* incomplete, wait for more */
    }
    /* No header found: keep the last MIN-1 bytes, drop the rest. */
    if (available > AT_MIN_PACKET_SIZE - 1) {
        buffer_consume(buf, available - (AT_MIN_PACKET_SIZE - 1));
    }
    return -1;
}

static void on_frame_received(const uint8_t *data, uint16_t length)
{
    if (data == NULL || length < 9) {
        ESP_LOGE(TAG, "RX drop: frame too short (%d)", length);
        return;
    }
    uint16_t header = (data[0] << 8) | data[1];
    if (header != AT_PROTOCOL_HEADER) {
        ESP_LOGE(TAG, "RX drop: bad header 0x%04X", header);
        return;
    }
    uint16_t version = (data[2] << 8) | data[3];
    if (version != AT_PROTOCOL_VERSION) {
        ESP_LOGE(TAG, "RX drop: unsupported version 0x%04X", version);
        return;
    }
    uint16_t action_id = (data[4] << 8) | data[5];
    uint16_t payload_len = (data[6] << 8) | data[7];
    if (payload_len > AT_UART_PAYLOAD_MAX || length != 9 + payload_len) {
        ESP_LOGE(TAG, "RX drop: length mismatch (payload=%d, frame=%d)", payload_len, length);
        return;
    }
    uint8_t got = at_checksum(data, length - 1);
    if (got != data[8 + payload_len]) {
        ESP_LOGE(TAG, "RX drop: checksum expect 0x%02X got 0x%02X", data[8 + payload_len], got);
        return;
    }

    const uint8_t *payload = (payload_len > 0) ? &data[8] : NULL;
    at_uart_cmd_t rsp_cmd = {0};
    if (claim_pending_rsp(action_id, &rsp_cmd)) {
        if (s_g.send_task) {
            xTaskNotifyGive(s_g.send_task);
        }
        if (rsp_cmd.rsp_cb) {
            rsp_cmd.rsp_cb(payload, payload_len, rsp_cmd.user_data);
        } else if (s_g.async_cb) {
            s_g.async_cb(action_id, payload, payload_len, s_g.async_ctx);
        }
    } else if (s_g.async_cb) {
        s_g.async_cb(action_id, payload, payload_len, s_g.async_ctx);
    }
}

/* ── tasks ───────────────────────────────────────────────────────────────── */

static void at_recv_task(void *arg)
{
    (void)arg;
    uint8_t *temp = app_mem_alloc_psram(AT_UART_RX_BUF_SIZE);
    uint8_t *pkt = app_mem_alloc_psram(AT_PACKET_BUFFER_SIZE);
    if (!temp || !pkt) {
        ESP_LOGE(TAG, "RX task: OOM");
        app_mem_free(temp);
        app_mem_free(pkt);
        vTaskDelete(NULL);
        return;
    }
    buffer_init(&s_g.rx_buffer);
    ESP_LOGI(TAG, "RX task started");
    while (s_g.running) {
        int len = uart_read_bytes(AT_UART_NUM, temp, AT_UART_RX_BUF_SIZE, pdMS_TO_TICKS(20));
        if (len <= 0) {
            continue;
        }
        buffer_append(&s_g.rx_buffer, temp, len);
        uint16_t packet_len = 0;
        while (find_complete_packet(&s_g.rx_buffer, &packet_len) == 0) {
            if (buffer_peek(&s_g.rx_buffer, pkt, packet_len) == packet_len) {
                on_frame_received(pkt, packet_len);
                buffer_consume(&s_g.rx_buffer, packet_len);
            } else {
                break;
            }
        }
        if (s_g.rx_buffer.data_len == AT_PACKET_BUFFER_SIZE) {
            ESP_LOGW(TAG, "RX buffer full, reset");
            buffer_init(&s_g.rx_buffer);
        }
    }
    app_mem_free(temp);
    app_mem_free(pkt);
    vTaskDelete(NULL);
}

static void at_usj_recv_task(void *arg)
{
    (void)arg;
    uint8_t *temp = app_mem_alloc_psram(AT_UART_RX_BUF_SIZE);
    uint8_t *pkt = app_mem_alloc_psram(AT_PACKET_BUFFER_SIZE);
    if (!temp || !pkt) {
        ESP_LOGE(TAG, "USB-JTAG RX task: OOM");
        app_mem_free(temp);
        app_mem_free(pkt);
        vTaskDelete(NULL);
        return;
    }
    buffer_init(&s_g.usj_buffer);
    ESP_LOGI(TAG, "USB-JTAG command receiver started");
    uint32_t stale_ticks = 0;
    while (s_g.running) {
        int len = usb_serial_jtag_read_bytes(temp, AT_UART_RX_BUF_SIZE, pdMS_TO_TICKS(20));
        if (len <= 0) {
            /* A partial frame with no further bytes (~1.5s): treat as an
               aborted transfer and flush, else it wedges framing forever. */
            if (s_g.usj_buffer.data_len > 0 && ++stale_ticks >= AT_USJ_STALE_TICKS) {
                ESP_LOGW(TAG, "USB-JTAG stale partial frame, flush");
                buffer_init(&s_g.usj_buffer);
                stale_ticks = 0;
            }
            continue;
        }
        stale_ticks = 0;
        buffer_append(&s_g.usj_buffer, temp, len);
        uint16_t packet_len = 0;
        while (find_complete_packet(&s_g.usj_buffer, &packet_len) == 0) {
            if (buffer_peek(&s_g.usj_buffer, pkt, packet_len) == packet_len) {
                on_frame_received(pkt, packet_len);
                buffer_consume(&s_g.usj_buffer, packet_len);
            } else {
                break;
            }
        }
        if (s_g.usj_buffer.data_len == AT_PACKET_BUFFER_SIZE) {
            ESP_LOGW(TAG, "USB-JTAG buffer full, reset");
            buffer_init(&s_g.usj_buffer);
        }
    }
    app_mem_free(temp);
    app_mem_free(pkt);
    vTaskDelete(NULL);
}

static void at_send_task(void *arg)
{
    (void)arg;
    while (s_g.running) {
        if (xQueueReceive(s_g.tx_queue, &s_g.current_cmd, pdMS_TO_TICKS(100)) != pdTRUE) {
            continue;
        }
        (void)ulTaskNotifyTake(pdTRUE, 0);

        xSemaphoreTake(s_g.rsp_lock, portMAX_DELAY);
        s_g.waiting_rsp = true;
        xSemaphoreGive(s_g.rsp_lock);

        at_send_frame(&s_g.current_cmd);

        if (s_g.current_cmd.rsp_cb &&
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(s_g.current_cmd.timeout_ms)) == 0) {
            at_uart_cmd_t timeout_cmd = {0};
            if (timeout_claim_rsp(&timeout_cmd)) {
                ESP_LOGW(TAG, "Action 0x%04X: response timeout", timeout_cmd.action_id);
            }
        }
    }
    vTaskDelete(NULL);
}

static bool transceiver_send(const at_uart_cmd_t *cmd)
{
    if (!s_g.tx_queue || uxQueueSpacesAvailable(s_g.tx_queue) == 0) {
        return false;
    }
    return xQueueSend(s_g.tx_queue, cmd, pdMS_TO_TICKS(1000)) == pdTRUE;
}

/* ── public API ──────────────────────────────────────────────────────────── */

bool drv_at_uart_send(uint16_t action_id, uint16_t rsp_action_id, const uint8_t *payload,
                      uint16_t len, uint32_t timeout_ms, at_uart_rsp_cb_t rsp_cb, void *user_data)
{
    if (len > AT_UART_PAYLOAD_MAX) {
        ESP_LOGE(TAG, "Send failed: payload %d exceeds max %d", len, AT_UART_PAYLOAD_MAX);
        return false;
    }
    at_uart_cmd_t cmd = {0};
    cmd.action_id = action_id;
    cmd.rsp_action_id = rsp_action_id;
    cmd.payload_len = len;
    cmd.timeout_ms = timeout_ms;
    cmd.rsp_cb = rsp_cb;
    cmd.user_data = user_data;
    if (len > 0 && payload) {
        memcpy(cmd.payload, payload, len);
    }
    return transceiver_send(&cmd);
}

bool drv_at_uart_raw_send(uint16_t action_id, const uint8_t *payload, uint16_t len)
{
    if (len > AT_UART_PAYLOAD_MAX) {
        ESP_LOGE(TAG, "Raw send failed: payload %d exceeds max %d", len, AT_UART_PAYLOAD_MAX);
        return false;
    }
    at_uart_cmd_t cmd = {0};
    cmd.action_id = action_id;
    cmd.payload_len = len;
    if (len > 0 && payload) {
        memcpy(cmd.payload, payload, len);
    }
    return at_send_frame(&cmd);
}

esp_err_t drv_at_uart_init(const drv_at_uart_config_t *config)
{
    if (s_g.running) {
        ESP_LOGE(TAG, "Init failed: already initialised");
        return ESP_ERR_INVALID_STATE;
    }
    memset(&s_g, 0, sizeof(s_g));
    if (config) {
        s_g.async_cb = config->async_cb;
        s_g.async_ctx = config->ctx;
    }

    uart_config_t cfg = {
        .baud_rate = AT_UART_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    if (uart_param_config(AT_UART_NUM, &cfg) != ESP_OK ||
        uart_set_pin(AT_UART_NUM, AT_UART_TX_PIN, AT_UART_RX_PIN,
                     UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK ||
        uart_driver_install(AT_UART_NUM, AT_UART_RX_BUF_SIZE, AT_UART_TX_BUF_SIZE, 0, NULL, 0) != ESP_OK) {
        ESP_LOGE(TAG, "Init failed: UART1 driver install/config error");
        return ESP_FAIL;
    }

    s_g.rsp_lock = xSemaphoreCreateMutex();
    s_g.tx_queue = xQueueCreateWithCaps(AT_TX_QUEUE_LEN, sizeof(at_uart_cmd_t), MALLOC_CAP_SPIRAM);
    if (!s_g.rsp_lock || !s_g.tx_queue) {
        ESP_LOGE(TAG, "Init failed: OOM for lock/queue");
        if (s_g.rsp_lock) { vSemaphoreDelete(s_g.rsp_lock); s_g.rsp_lock = NULL; }
        if (s_g.tx_queue) { vQueueDeleteWithCaps(s_g.tx_queue); s_g.tx_queue = NULL; }
        uart_driver_delete(AT_UART_NUM);
        return ESP_ERR_NO_MEM;
    }

    s_g.running = true;

    app_task_spec_t rx_spec = {
        .name = "at_rx", .fn = at_recv_task, .stack_bytes = APP_TASK_STACK_AT_RX,
        .priority = APP_TASK_PRIO_AT_RX, .core_id = APP_TASK_CORE_ANY, .caps = 0,
    };
    app_task_spec_t tx_spec = {
        .name = "at_tx", .fn = at_send_task, .stack_bytes = APP_TASK_STACK_AT_TX,
        .priority = APP_TASK_PRIO_AT_TX, .core_id = APP_TASK_CORE_ANY, .caps = 0,
    };
    if (app_task_create(&rx_spec, NULL, NULL) != ESP_OK ||
        app_task_create(&tx_spec, NULL, &s_g.send_task) != ESP_OK) {
        ESP_LOGE(TAG, "Init failed: could not create AT tasks");
        s_g.running = false;
        return ESP_ERR_NO_MEM;
    }

    /* USB-Serial-JTAG command mirror: let a PC send AT command frames over the
       native USB (VID 303A) so the module control channel works without a
       UART1 adapter. Best-effort: if the console already owns the driver, the
       install fails and the mirror is simply disabled (UART1 still works). */
    usb_serial_jtag_driver_config_t usj_cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    usj_cfg.rx_buffer_size = AT_USJ_RX_BUF_SIZE;
    if (usb_serial_jtag_driver_install(&usj_cfg) == ESP_OK) {
        app_task_spec_t usj_spec = {
            .name = "at_usj", .fn = at_usj_recv_task, .stack_bytes = APP_TASK_STACK_AT_RX,
            .priority = APP_TASK_PRIO_AT_RX, .core_id = APP_TASK_CORE_ANY, .caps = 0,
        };
        if (app_task_create(&usj_spec, NULL, NULL) == ESP_OK) {
            s_g.usj_installed = true;
            ESP_LOGI(TAG, "USB-JTAG command mirror up");
        } else {
            ESP_LOGW(TAG, "USB-JTAG command mirror: task create failed, disabled");
        }
    } else {
        ESP_LOGW(TAG, "USB-JTAG driver install failed (console may own it); mirror disabled");
    }

    ESP_LOGI(TAG, "Init 'drv_at_uart': UART1 %d up", AT_UART_BAUD);
    return ESP_OK;
}
