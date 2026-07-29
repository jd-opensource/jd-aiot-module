#include "drv_at_uart.h"

#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/types.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"

#include "joyinside_log.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"

#include "app_mem.h"
#include "app_task.h"
#include "app_task_prio.h"

#include "xmodem.h"
#include "xmodem_transmitter.h"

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

/* XMODEM transmit-mode poll cadence. The xmodem transmitter is a poll-driven
   state machine with no blocking primitive to wait on, so the RX task steps it
   in a loop; 10ms matches the reference and the ~11ms wire time of one 128-byte
   block at 115200 baud, so servicing latency never bounds throughput. */
#define AT_XMODEM_POLL_MS       10

static const char *TAG = "drv_at_uart";

typedef enum {
    AT_UART_MODE_AT = 0,   /*!< Normal framed AT command traffic */
    AT_UART_MODE_XMODEM,   /*!< Exclusive XMODEM firmware transmit */
} at_uart_mode_t;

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
    /* XMODEM transmit mode. `mode` is read locklessly on the TX paths (an aligned
       enum read is atomic); its transitions and the transmitter fd/handle are
       serialised by xmodem_lock, because the enter handler runs on whichever RX
       task delivered READ_OTA_START — the UART1 task OR the USB-JTAG mirror task,
       not a single writer. The transfer loop itself only runs on the UART1 task. */
    volatile at_uart_mode_t   mode;
    SemaphoreHandle_t         xmodem_lock;
    int                       xmodem_fd;
    size_t                    xmodem_size;   /* block-aligned transmit size */
    xmodem_handle_t           xmodem;
    at_uart_xmodem_done_cb_t  xmodem_done_cb;
    void                     *xmodem_done_ctx;
    /* US673 LOTA bridge (passthrough). When raw_active() is true the USB-JTAG task
       stops AT-framing and forwards raw PC bytes to raw_sink (-> US673 UART2). Set
       once at wire-up; read on the USB-JTAG RX task. */
    drv_at_uart_raw_active_cb_t raw_active;
    drv_at_uart_raw_sink_cb_t   raw_sink;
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
    joyinside_log_info(TAG, "TX action=0x%04X len=%d frame=%d", cmd->action_id, cmd->payload_len, idx);
    joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_INFO, frame, idx);
    uart_write_bytes(AT_UART_NUM, frame, idx);
    /* Also mirror the frame to USB-JTAG so a PC on the native USB (VID 303A) —
       which sends command frames via at_usj_recv_task — receives our responses;
       without this the device->PC direction is dead over USB and the tool can't
       tell success from failure.

       Best-effort and NON-BLOCKING (timeout 0). This is the base of ALL AT TX
       (cloud TTS chunk loop, US673 command frames, every RSP), so it must never
       stall the product path. When no host drains the USB-JTAG TX FIFO (device on
       a charger, USB not enumerated, port not opened) the driver ringbuffer stays
       full; a blocking write would burn its whole timeout on *every* frame and
       drag the dialogue/TTS pipeline into second-long stalls. With timeout 0 the
       write returns at once, dropping the frame instead. A frame may likewise be
       dropped/truncated when the ring is momentarily full even with a host
       attached — acceptable for a debug mirror: UART1 already carried the frame,
       and the PC's header-scan parser discards a partial frame so the tool just
       retries. Frames interleave with log lines at chunk boundaries; that parser
       tolerates it (this is not whole-frame-vs-whole-line atomic — only a single
       ringbuffer send is atomic under the driver lock). Tearing is a non-issue
       now that usb_serial_jtag_vfs_use_driver() routes console TX through the
       same driver ringbuffer rather than the racy direct-FIFO ll path. */
    if (s_g.usj_installed) {
        usb_serial_jtag_write_bytes(frame, idx, 0);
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
        joyinside_log_warn(TAG, "RX buffer overflow, dropping %d bytes", len - available);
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
            joyinside_log_warn(TAG, "Discarded %d bytes: bad version", i + 2);
            return -1;
        }
        uint16_t len_pos = (peek_pos + 6) % AT_PACKET_BUFFER_SIZE;
        uint16_t payload_len = (buf->buffer[len_pos] << 8) |
                               buf->buffer[(len_pos + 1) % AT_PACKET_BUFFER_SIZE];
        uint16_t total = 9 + payload_len;
        if (total > AT_PACKET_BUFFER_SIZE) {
            buffer_consume(buf, 9);
            joyinside_log_warn(TAG, "Discarded oversize packet claim (len=%d)", payload_len);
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
        joyinside_log_err(TAG, "RX drop: frame too short (%d)", length);
        return;
    }
    uint16_t header = (data[0] << 8) | data[1];
    if (header != AT_PROTOCOL_HEADER) {
        joyinside_log_err(TAG, "RX drop: bad header 0x%04X", header);
        return;
    }
    uint16_t version = (data[2] << 8) | data[3];
    if (version != AT_PROTOCOL_VERSION) {
        joyinside_log_err(TAG, "RX drop: unsupported version 0x%04X", version);
        return;
    }
    uint16_t action_id = (data[4] << 8) | data[5];
    uint16_t payload_len = (data[6] << 8) | data[7];
    if (payload_len > AT_UART_PAYLOAD_MAX || length != 9 + payload_len) {
        joyinside_log_err(TAG, "RX drop: length mismatch (payload=%d, frame=%d)", payload_len, length);
        return;
    }
    uint8_t got = at_checksum(data, length - 1);
    if (got != data[8 + payload_len]) {
        joyinside_log_err(TAG, "RX drop: checksum expect 0x%02X got 0x%02X", data[8 + payload_len], got);
        return;
    }

    joyinside_log_info(TAG, "RX action=0x%04X len=%d frame=%d", action_id, payload_len, length);
    joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_INFO, data, length);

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

/* ── XMODEM transmit mode ────────────────────────────────────────────────── */

/* Transmitter callbacks (ported 1:1 from the reference xmodem_ota.c). They drive
   UART1 and the open firmware fd directly; the xmodem lib polls them from the RX
   task via xmodem_transmit_process(). */

static int xmodem_uart_write(const uint32_t len, uint8_t *data, uint8_t *write_status)
{
    int ret = uart_write_bytes(AT_UART_NUM, (const char *)data, len);
    *write_status = (ret == (int)len);
    return ret;
}

static int xmodem_uart_read(const uint32_t len, uint8_t *data, uint32_t *read_size)
{
    int ret = uart_read_bytes(AT_UART_NUM, data, len, pdMS_TO_TICKS(AT_XMODEM_POLL_MS));
    if (ret > 0) {
        *read_size = ret;
        return true;
    }
    *read_size = 0;
    return false;
}

static int xmodem_get_fireware_data(const uint32_t offset, uint8_t *buffer, size_t buffer_size)
{
    if (s_g.xmodem_fd < 0) {
        return 0;
    }
    if (lseek(s_g.xmodem_fd, (off_t)offset, SEEK_SET) < 0) {
        joyinside_log_err(TAG, "XMODEM lseek failed, errno=%d", errno);
        return 0;
    }
    ssize_t ret = read(s_g.xmodem_fd, buffer, buffer_size);
    if (ret < 0) {
        joyinside_log_err(TAG, "XMODEM read failed, errno=%d", errno);
        return 0;
    }
    /* Pad the final short block with CTRL-Z, as XMODEM requires. */
    if ((size_t)ret < buffer_size) {
        memset(buffer + ret, CTRL_Z, buffer_size - ret);
    }
    return buffer_size;
}

static int xmodem_is_inbound_empty(void)
{
    size_t size = 0;
    uart_get_buffered_data_len(AT_UART_NUM, &size);
    return size == 0;
}

static int xmodem_is_outbound_full(void)
{
    return false;
}

static esp_err_t xmodem_transmitter_open(const char *fireware_path, size_t fireware_size)
{
    s_g.xmodem_fd = open(fireware_path, O_RDONLY);
    if (s_g.xmodem_fd < 0) {
        joyinside_log_err(TAG, "XMODEM: open %s failed", fireware_path);
        return ESP_FAIL;
    }
    /* Round the transmit size up to a whole XMODEM block. */
    size_t mod = fireware_size % XMODEM_BLOCK_SIZE;
    s_g.xmodem_size = fireware_size + XMODEM_BLOCK_SIZE - mod;

    s_g.xmodem = xmodem_transmit_create(s_g.xmodem_size);
    if (!s_g.xmodem) {
        joyinside_log_err(TAG, "XMODEM: create transmitter failed");
        close(s_g.xmodem_fd);
        s_g.xmodem_fd = -1;
        return ESP_FAIL;
    }
    xmodem_transmitter_set_callback_write(s_g.xmodem, xmodem_uart_write);
    xmodem_transmitter_set_callback_read(s_g.xmodem, xmodem_uart_read);
    xmodem_transmitter_set_callback_get_buffer(s_g.xmodem, xmodem_get_fireware_data);
    xmodem_transmitter_set_callback_is_inbound_empty(s_g.xmodem, xmodem_is_inbound_empty);
    xmodem_transmitter_set_callback_is_outbound_full(s_g.xmodem, xmodem_is_outbound_full);
    return ESP_OK;
}

static void xmodem_transmitter_close(void)
{
    if (s_g.xmodem) {
        xmodem_transmit_destory(s_g.xmodem);
        s_g.xmodem = NULL;
    }
    if (s_g.xmodem_fd >= 0) {
        close(s_g.xmodem_fd);
        s_g.xmodem_fd = -1;
    }
}

/* Leave XMODEM mode and return to AT framing (runs on the RX task). */
static void xmodem_exit_mode(void)
{
    joyinside_log_info(TAG, "exit XMODEM mode");
    uart_flush_input(AT_UART_NUM);
    xSemaphoreTake(s_g.xmodem_lock, portMAX_DELAY);
    s_g.mode = AT_UART_MODE_AT;
    xmodem_transmitter_close();
    xSemaphoreGive(s_g.xmodem_lock);
}

/* ── tasks ───────────────────────────────────────────────────────────────── */

static void at_recv_task(void *arg)
{
    (void)arg;
    uint8_t *temp = app_mem_alloc_psram(AT_UART_RX_BUF_SIZE);
    uint8_t *pkt = app_mem_alloc_psram(AT_PACKET_BUFFER_SIZE);
    if (!temp || !pkt) {
        joyinside_log_err(TAG, "RX task: OOM");
        app_mem_free(temp);
        app_mem_free(pkt);
        vTaskDelete(NULL);
        return;
    }
    buffer_init(&s_g.rx_buffer);
    joyinside_log_info(TAG, "RX task started");
    while (s_g.running) {
        if (s_g.mode == AT_UART_MODE_XMODEM) {
            /* Exclusive firmware transfer: step the XMODEM state machine and do
               no AT framing. On a terminal state, leave the mode and notify the
               cloud layer (which reports the OTA result) via the injected cb. */
            xmodem_transmit_process(s_g.xmodem, xTaskGetTickCount() * portTICK_PERIOD_MS);
            xmodem_transmit_status_t st = xmodem_transmit_state(s_g.xmodem);
            if (st == XMODEM_TRANSMIT_COMPLETE || st == XMODEM_TRANSMIT_ABOUT_TRANSFER) {
                bool ok = (st == XMODEM_TRANSMIT_COMPLETE);
                joyinside_log_info(TAG, "XMODEM transmit %s", ok ? "complete" : "failed");
                xmodem_exit_mode();
                if (s_g.xmodem_done_cb) {
                    s_g.xmodem_done_cb(ok, s_g.xmodem_done_ctx);
                }
            }
            vTaskDelay(pdMS_TO_TICKS(AT_XMODEM_POLL_MS));
            continue;
        }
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
            joyinside_log_warn(TAG, "RX buffer full, reset");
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
        joyinside_log_err(TAG, "USB-JTAG RX task: OOM");
        app_mem_free(temp);
        app_mem_free(pkt);
        vTaskDelete(NULL);
        return;
    }
    buffer_init(&s_g.usj_buffer);
    joyinside_log_info(TAG, "USB-JTAG command receiver started");
    uint32_t stale_ticks = 0;
    while (s_g.running) {
        int len = usb_serial_jtag_read_bytes(temp, AT_UART_RX_BUF_SIZE, pdMS_TO_TICKS(20));
        /* US673 LOTA bridge: forward raw PC bytes to US673, skip AT framing. The
           idle-timeout/exit is owned by the US673 driver's RX task. */
        if (s_g.raw_active && s_g.raw_active()) {
            if (len > 0 && s_g.raw_sink) {
                s_g.raw_sink(temp, len);
            }
            continue;
        }
        if (len <= 0) {
            /* A partial frame with no further bytes (~1.5s): treat as an
               aborted transfer and flush, else it wedges framing forever. */
            if (s_g.usj_buffer.data_len > 0 && ++stale_ticks >= AT_USJ_STALE_TICKS) {
                joyinside_log_warn(TAG, "USB-JTAG stale partial frame, flush");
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
            joyinside_log_warn(TAG, "USB-JTAG buffer full, reset");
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
        /* XMODEM owns UART1 exclusively; drop any command that slipped through
           the enqueue guard so a stray AT frame can't corrupt the transfer. */
        if (s_g.mode == AT_UART_MODE_XMODEM) {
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
                joyinside_log_warn(TAG, "Action 0x%04X: response timeout", timeout_cmd.action_id);
                if (timeout_cmd.rsp_cb) {
                    /* Invoke the callback once with a NULL payload so the caller
                       releases the pending request (and can answer any upstream
                       query) instead of leaking it. The rsp_lock claim guarantees
                       exactly one of this timeout path / the RX response path
                       fires the callback. */
                    timeout_cmd.rsp_cb(NULL, 0, timeout_cmd.user_data);
                }
            }
        }
    }
    /* Stack lives in PSRAM (tx_spec.caps = MALLOC_CAP_SPIRAM), so self-deletion
       must free it via the WithCaps variant or the external stack block leaks. */
    vTaskDeleteWithCaps(NULL);
}

static bool transceiver_send(const at_uart_cmd_t *cmd)
{
    if (!s_g.tx_queue || uxQueueSpacesAvailable(s_g.tx_queue) == 0) {
        return false;
    }
    if (s_g.mode == AT_UART_MODE_XMODEM) {
        return false;
    }
    return xQueueSend(s_g.tx_queue, cmd, pdMS_TO_TICKS(1000)) == pdTRUE;
}

/* ── public API ──────────────────────────────────────────────────────────── */

bool drv_at_uart_send(uint16_t action_id, uint16_t rsp_action_id, const uint8_t *payload,
                      uint16_t len, uint32_t timeout_ms, at_uart_rsp_cb_t rsp_cb, void *user_data)
{
    if (len > AT_UART_PAYLOAD_MAX) {
        joyinside_log_err(TAG, "Send failed: payload %d exceeds max %d", len, AT_UART_PAYLOAD_MAX);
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
        joyinside_log_err(TAG, "Raw send failed: payload %d exceeds max %d", len, AT_UART_PAYLOAD_MAX);
        return false;
    }
    if (s_g.mode == AT_UART_MODE_XMODEM) {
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

void drv_at_uart_flush_tx(void)
{
    uart_wait_tx_done(AT_UART_NUM, portMAX_DELAY);
}

void drv_at_uart_set_xmodem_done_cb(at_uart_xmodem_done_cb_t cb, void *ctx)
{
    s_g.xmodem_done_cb = cb;
    s_g.xmodem_done_ctx = ctx;
}

esp_err_t drv_at_uart_xmodem_prepare(const char *fireware_path, size_t fireware_size)
{
    if (!s_g.running) {
        return ESP_ERR_INVALID_STATE;
    }
    joyinside_log_info(TAG, "XMODEM prepare: %s (%u bytes)", fireware_path, (unsigned)fireware_size);
    /* Serialise check-and-open so two near-simultaneous READ_OTA_START frames
       (one on UART1, one on the USB-JTAG mirror) can't both open a transmitter
       and leak an fd / clobber the handle. */
    xSemaphoreTake(s_g.xmodem_lock, portMAX_DELAY);
    esp_err_t err;
    if (s_g.mode == AT_UART_MODE_XMODEM || s_g.xmodem) {
        joyinside_log_warn(TAG, "XMODEM already active");
        err = ESP_ERR_INVALID_STATE;
    } else {
        err = xmodem_transmitter_open(fireware_path, fireware_size);
    }
    xSemaphoreGive(s_g.xmodem_lock);
    return err;
}

void drv_at_uart_xmodem_commit(void)
{
    xSemaphoreTake(s_g.xmodem_lock, portMAX_DELAY);
    if (!s_g.xmodem) {
        xSemaphoreGive(s_g.xmodem_lock);
        joyinside_log_err(TAG, "XMODEM commit with nothing prepared");
        return;
    }
    joyinside_log_info(TAG, "enter XMODEM mode");
    /* Let the caller's just-sent start-response frame fully leave the wire, then
       clear RX so the transfer begins from a clean line. */
    uart_wait_tx_done(AT_UART_NUM, portMAX_DELAY);
    uart_flush_input(AT_UART_NUM);
    s_g.mode = AT_UART_MODE_XMODEM;
    xSemaphoreGive(s_g.xmodem_lock);
}

void drv_at_uart_xmodem_abort(void)
{
    xSemaphoreTake(s_g.xmodem_lock, portMAX_DELAY);
    if (s_g.mode != AT_UART_MODE_XMODEM) {
        xmodem_transmitter_close();   /* prepared-but-not-committed: undo it */
    }
    /* else: committed already; the RX task owns teardown */
    xSemaphoreGive(s_g.xmodem_lock);
}

/* ── US673 LOTA bridge (raw passthrough) ─────────────────────────────────── */

void drv_at_uart_set_raw_passthrough(drv_at_uart_raw_active_cb_t active, drv_at_uart_raw_sink_cb_t sink)
{
    s_g.raw_active = active;
    s_g.raw_sink = sink;
}

void drv_at_uart_usj_write_raw(const uint8_t *data, int len)
{
    if (s_g.usj_installed && data && len > 0) {
        usb_serial_jtag_write_bytes(data, len, pdMS_TO_TICKS(100));
    }
}

esp_err_t drv_at_uart_init(const drv_at_uart_config_t *config)
{
    if (s_g.running) {
        joyinside_log_err(TAG, "Init failed: already initialised");
        return ESP_ERR_INVALID_STATE;
    }
    memset(&s_g, 0, sizeof(s_g));
    s_g.xmodem_fd = -1;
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
        joyinside_log_err(TAG, "Init failed: UART1 driver install/config error");
        return ESP_FAIL;
    }

    s_g.rsp_lock = xSemaphoreCreateMutex();
    s_g.xmodem_lock = xSemaphoreCreateMutex();
    s_g.tx_queue = xQueueCreateWithCaps(AT_TX_QUEUE_LEN, sizeof(at_uart_cmd_t), MALLOC_CAP_SPIRAM);
    if (!s_g.rsp_lock || !s_g.xmodem_lock || !s_g.tx_queue) {
        joyinside_log_err(TAG, "Init failed: OOM for lock/queue");
        if (s_g.rsp_lock) { vSemaphoreDelete(s_g.rsp_lock); s_g.rsp_lock = NULL; }
        if (s_g.xmodem_lock) { vSemaphoreDelete(s_g.xmodem_lock); s_g.xmodem_lock = NULL; }
        if (s_g.tx_queue) { vQueueDeleteWithCaps(s_g.tx_queue); s_g.tx_queue = NULL; }
        uart_driver_delete(AT_UART_NUM);
        return ESP_ERR_NO_MEM;
    }

    s_g.running = true;

    app_task_spec_t rx_spec = {
        .name = "at_rx", .fn = at_recv_task, .stack_bytes = APP_TASK_STACK_AT_RX,
        .priority = APP_TASK_PRIO_AT_RX, .core_id = APP_TASK_CORE_ANY, .caps = 0,
    };
    /* at_tx stack in PSRAM: it only marshals commands off tx_queue and blocks on
       notifications — no ISR-context or DMA use — so an external-memory stack is
       safe and reclaims ~6K internal SRAM (matches the legacy layout). */
    app_task_spec_t tx_spec = {
        .name = "at_tx", .fn = at_send_task, .stack_bytes = APP_TASK_STACK_AT_TX,
        .priority = APP_TASK_PRIO_AT_TX, .core_id = APP_TASK_CORE_ANY, .caps = MALLOC_CAP_SPIRAM,
    };
    if (app_task_create(&rx_spec, NULL, NULL) != ESP_OK ||
        app_task_create(&tx_spec, NULL, &s_g.send_task) != ESP_OK) {
        joyinside_log_err(TAG, "Init failed: could not create AT tasks");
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
        /* Route the console's USB-JTAG *output* through the same driver too.
           By default the secondary console writes via the no-driver ll path
           (busy-wait direct to the TX FIFO). With the driver now installed for
           RX, that direct path races the driver's interrupt on the shared TX
           FIFO/flush and tears log lines (the PC monitor then sees stray
           fragments like a lone "92"). Switching the VFS to the driver makes
           TX interrupt-driven and serialized on the driver's own lock — one
           coherent path for both read and write. */
        usb_serial_jtag_vfs_use_driver();
        app_task_spec_t usj_spec = {
            .name = "at_usj", .fn = at_usj_recv_task, .stack_bytes = APP_TASK_STACK_AT_USJ,
            .priority = APP_TASK_PRIO_AT_RX, .core_id = APP_TASK_CORE_ANY, .caps = 0,
        };
        if (app_task_create(&usj_spec, NULL, NULL) == ESP_OK) {
            s_g.usj_installed = true;
            joyinside_log_info(TAG, "USB-JTAG command mirror up");
        } else {
            joyinside_log_warn(TAG, "USB-JTAG command mirror: task create failed, disabled");
        }
    } else {
        joyinside_log_warn(TAG, "USB-JTAG driver install failed (console may own it); mirror disabled");
    }

    joyinside_log_info(TAG, "Init 'drv_at_uart': UART1 %d up", AT_UART_BAUD);
    return ESP_OK;
}
