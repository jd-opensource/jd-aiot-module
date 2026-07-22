#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "driver/uart.h"
#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "joyinside_time.h"

#include "joyinside_log.h"
#include "protocol.h"
#include "spec_protocol.h"
#include "uart_handler.h"
#include "joyinside_err.h"

#include "xmodem_ota.h"
#include "xmodem_transmitter.h"
#include "cloud.h"
#include "ota.h"
#include "ota_message.h"
#include "cias_uart_codec.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#define UART_PORT_NUM                   UART_NUM_1
#define UART_BAUD_RATE                  115200
#define UART_RX_BUF_SIZE                (1024)
#define UART_TX_BUF_SIZE                (1024)
#define PROTOCOL_PAYLOAD_LEN_MAX        (500)

// 数据包缓冲区管理
#define PACKET_BUFFER_SIZE              (1024)
#define MIN_PACKET_SIZE                 (9)
#define PROTOCOL_HEADER_0               0x41  // 'A'
#define PROTOCOL_HEADER_1               0x54  // 'T'

#define UART_TX_PIN                     GPIO_NUM_11
#define UART_RX_PIN                     GPIO_NUM_12

#define FRAME_HEADER_LEN                (2)
#define UART_PROTOCOL_HEADER            0x4154
#define UART_PROTOCOL_VERSION           0x0001

#define UART_TX_QUEUE_SIZE              10

// 数据包缓冲区结构
typedef struct {
    uint8_t buffer[PACKET_BUFFER_SIZE];
    uint16_t write_pos;
    uint16_t read_pos;
    uint16_t data_len;
} packet_buffer_t;


typedef void (*uart_async_cb_t)(uint16_t action_id, uint8_t *payload, uint16_t payload_len, void *user_data);

typedef struct {
    packet_buffer_t rx_buffer;
    QueueHandle_t uart_tx_queue;
    uart_cmd_t current_cmd;
    bool waiting_rsp;
    uart_async_cb_t async_cb;
    TaskHandle_t send_task_handle;
    SemaphoreHandle_t rsp_lock;

    uart_protocol_mode_t mode;
}uart_t;

uart_t *_g_uart = NULL;

// 待机低功耗: 保存两个 UART/USB 收码任务句柄, 供 uart_handler_rx_suspend() 挂起/恢复。
// 待机期这俩任务只是每 20ms 空读超时(无数据)却把 CPU 从 light sleep 唤醒, 挂起以延长睡眠窗口。
static TaskHandle_t s_uart_rx_task = NULL;    // uart_recvive_task(UART1 AT 协议)
static TaskHandle_t s_usj_rx_task  = NULL;    // usj_cmd_recv_task(USB-Serial-JTAG 命令)

static bool uart_claim_pending_rsp(uint16_t action_id, uart_cmd_t *cmd_out)
{
    if (!_g_uart || !_g_uart->rsp_lock) {
        return false;
    }

    bool claimed = false;
    xSemaphoreTake(_g_uart->rsp_lock, portMAX_DELAY);
    if (_g_uart->waiting_rsp && action_id == _g_uart->current_cmd.rsp_action_id) {
        if (cmd_out) {
            *cmd_out = _g_uart->current_cmd;
        }
        _g_uart->waiting_rsp = false;
        _g_uart->current_cmd.rsp_cb = NULL;
        _g_uart->current_cmd.user_data = NULL;
        claimed = true;
    }
    xSemaphoreGive(_g_uart->rsp_lock);
    return claimed;
}

static bool uart_timeout_claim_rsp(uart_cmd_t *cmd_out)
{
    if (!_g_uart || !_g_uart->rsp_lock) {
        return false;
    }

    bool claimed = false;
    xSemaphoreTake(_g_uart->rsp_lock, portMAX_DELAY);
    if (_g_uart->waiting_rsp) {
        if (cmd_out) {
            *cmd_out = _g_uart->current_cmd;
        }
        _g_uart->waiting_rsp = false;
        _g_uart->current_cmd.rsp_cb = NULL;
        _g_uart->current_cmd.user_data = NULL;
        claimed = true;
    }
    xSemaphoreGive(_g_uart->rsp_lock);
    return claimed;
}

static void uart_set_waiting_rsp(bool waiting_rsp)
{
    if (!_g_uart) {
        return;
    }

    if (_g_uart->rsp_lock) {
        xSemaphoreTake(_g_uart->rsp_lock, portMAX_DELAY);
        _g_uart->waiting_rsp = waiting_rsp;
        xSemaphoreGive(_g_uart->rsp_lock);
    } else {
        _g_uart->waiting_rsp = waiting_rsp;
    }
}

int uart_enter_xmodem_mode(char *fireware_path, size_t fireware_size) 
{
    int ret = JOYINSIDE_ERR_OK;
    joyinside_log_info("enter XMODEM mode");

    uart_wait_tx_done(UART_PORT_NUM, portMAX_DELAY);

    uart_flush(UART_PORT_NUM);
    uart_flush_input(UART_PORT_NUM);

    /* xmodem_start */
    void *xmodem_ctx = xmodem_start(fireware_path, fireware_size);
    if (xmodem_ctx == NULL) {
        ret = JOYINSIDE_ERR_FAIL;
        joyinside_log_err("xmodem start failed");
        _g_uart->mode = UART_PROTOCOL_MODE_AT;
        uart_set_waiting_rsp(false);
    } else {
        _g_uart->mode = UART_PROTOCOL_MODE_XMODEM;
        uart_set_waiting_rsp(false);
    }
    return ret;
}
void uart_exit_xmodem_mode(void)
{
    joyinside_log_info("exit XMODEM mode");
    _g_uart->mode = UART_PROTOCOL_MODE_AT;
    uart_set_waiting_rsp(true);

    uart_flush(UART_PORT_NUM);
    uart_flush_input(UART_PORT_NUM);

    xmodem_stop();
}

static uint8_t calculate_checksum(const uint8_t *data, uint16_t length)
{
    uint8_t sum = 0;
    for (int i = 0; i < length; i++) {
        sum += data[i];
    }
    return sum & 0xFF;
}

bool uart_protocol_send(uint16_t action_id, uint16_t rsp_action_id, uint8_t *payload, uint16_t payload_len, uint32_t timeout_ms, uart_rsp_cb_t rsp_cb, void *user_data)
{
    uart_cmd_t cmd = {0};
    
    cmd.action_id = action_id;
    cmd.rsp_action_id = rsp_action_id;
    memcpy(cmd.payload, payload, payload_len);
    cmd.payload_len = payload_len;
    cmd.timeout_ms = timeout_ms;
    cmd.rsp_cb = rsp_cb;
    cmd.user_data = user_data;

    bool result = true;
#if 0
    while(1) {
        if (uart_transceiver_send(&cmd)) {
            break;
        } else {
            vTaskDelay(200/portTICK_PERIOD_MS);
        }
    }
#else
    result = uart_transceiver_send(&cmd);
#endif
    return result;
}

static bool uart_send_frame(uart_cmd_t *cmd)
{
    // 帧 = 8字节头 + payload(最大PROTOCOL_PAYLOAD_MAX_SZIE) + 1字节校验; 缓冲须 > payload上限, 否则栈溢出
    uint8_t frame[PROTOCOL_PAYLOAD_MAX_SZIE + 16] = {0};
    int idx = 0;

    frame[idx++] = PROTOCOL_HEADER_0;
    frame[idx++] = PROTOCOL_HEADER_1;
    frame[idx++] = UART_PROTOCOL_VERSION >> 8;
    frame[idx++] = UART_PROTOCOL_VERSION & 0xFF;
    frame[idx++] = cmd->action_id >> 8;
    frame[idx++] = cmd->action_id & 0xFF;
    frame[idx++] = cmd->payload_len >> 8;
    frame[idx++] = cmd->payload_len & 0xFF;

    if (cmd->payload_len != 0) {
        memcpy(&frame[idx], cmd->payload, cmd->payload_len);
        idx += cmd->payload_len;
    }

    int checksum = calculate_checksum(frame, idx);
    frame[idx++] = checksum;

    uart_write_bytes(UART_PORT_NUM, frame, idx);
    joyinside_log_debug("TX action = 0x%04X len = %d", cmd->action_id, cmd->payload_len);
    joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, frame, idx);
    return true;
}

bool uart_protocol_xmodem_send(uint16_t action_id, uint8_t *payload, uint16_t payload_len)
{
    if (payload_len > PROTOCOL_PAYLOAD_LEN_MAX) {
        return false;
    }

    uart_cmd_t cmd = {0x00};
    cmd.action_id = action_id;
    cmd.payload_len = payload_len;
    if (payload_len > 0)
        memcpy(cmd.payload, payload, payload_len);

    return uart_send_frame(&cmd);
}

bool uart_protocol_raw_send(uint16_t action_id, uint8_t *payload, uint16_t payload_len)
{
    if (payload_len > PROTOCOL_PAYLOAD_LEN_MAX) {
        return false;
    }
    if (_g_uart->mode == UART_PROTOCOL_MODE_XMODEM) {
        return false;
    }

    uart_cmd_t cmd = {0x00};
    cmd.action_id = action_id;
    cmd.payload_len = payload_len;
    if (payload_len > 0)
        memcpy(cmd.payload, payload, payload_len);

    return uart_send_frame(&cmd);
}

bool uart_protocol_raw_limit_send(uint16_t action_id, uint8_t *payload, uint16_t payload_len, int wait_limit)
{
    if (payload_len > PROTOCOL_PAYLOAD_LEN_MAX) {
        return false;
    }
    if (_g_uart->mode == UART_PROTOCOL_MODE_XMODEM) {
        return false;
    }

    if (uxQueueMessagesWaiting(_g_uart->uart_tx_queue) > wait_limit) {
        return false;
    }

    uart_cmd_t cmd = {0x00};
    cmd.action_id = action_id;
    cmd.payload_len = payload_len;
    if (payload_len > 0)
        memcpy(cmd.payload, payload, payload_len);

    return uart_send_frame(&cmd);
}

static error_code_t on_frame_received(uint8_t *data, uint16_t length)
{
    joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, (void *)data, length);
    if (data == NULL) {
        return ERROR_INVALID_DATA;
    }

    if (length < 9) {
        joyinside_log_err("Frame too short %d bytes", length);
        return ERROR_INVALID_FRAME;
    }

    uint16_t header = (data[0] << 8) | data[1];
    if (header != UART_PROTOCOL_HEADER) {
        joyinside_log_err("Invalid frame header: 0x%04X", header);
        return ERROR_INVALID_FRAME;
    }

    uint16_t version = (data[2] << 8) | data[3];
    if (version != UART_PROTOCOL_VERSION) {
        joyinside_log_err("Unsupported protocol version: 0x%04X", version);
        return ERROR_INVALID_FRAME;
    }

    uint16_t action_id = (data[4] << 8) | data[5];
    uint16_t payload_len = (data[6] << 8) | data[7];

    uint16_t expected_frame_len = 9 + payload_len;
    if (length != expected_frame_len) {
        joyinside_log_err("Frame length mismatch: expected %d bytes, got %d bytes", expected_frame_len, length);
        return ERROR_INVALID_FRAME;
    }

    uint8_t payload[PROTOCOL_PAYLOAD_LEN_MAX] = {0};
    if (payload_len > PROTOCOL_PAYLOAD_LEN_MAX) {
        joyinside_log_err("Payload length too long: %d bytes", payload_len);
        return ERROR_INVALID_FRAME;
    }
    if ((payload_len > 0) && (payload_len <= PROTOCOL_PAYLOAD_LEN_MAX)) {
        memcpy(payload, &data[8], payload_len);
    }
    uint8_t protocol_checksum = data[8 + payload_len];
    
    uint8_t checksum = calculate_checksum(data, length - 1);
    if (checksum != protocol_checksum) {
        joyinside_log_err("Checksum error: expect 0x%02X, got 0x%02X", protocol_checksum, checksum);
        return ERROR_CHECKSUM;
    }

    uart_cmd_t rsp_cmd = {0};

    if (uart_claim_pending_rsp(action_id, &rsp_cmd)) {
        if (_g_uart->send_task_handle != NULL) {
            xTaskNotifyGive(_g_uart->send_task_handle);
        }
        if (rsp_cmd.rsp_cb) {
            rsp_cmd.rsp_cb(payload, payload_len, rsp_cmd.user_data);
        } else {
            if (_g_uart->async_cb)
                _g_uart->async_cb(action_id, payload, payload_len, NULL);
        }
    } else {
        if (_g_uart->async_cb)
            _g_uart->async_cb(action_id, payload, payload_len, NULL);
    }

    #if 0
    if (_g_uart->waiting_rsp ) {
        _g_uart->waiting_rsp = false;
        if ( action_id == _g_uart->current_cmd.rsp_action_id ) {
            #if 0
            if (_g_uart->send_task_handle != NULL) {
                xTaskNotifyGive(_g_uart->send_task_handle);
            }
            #endif
            if (_g_uart->current_cmd.rsp_cb) {
                _g_uart->current_cmd.rsp_cb(payload, payload_len, _g_uart->current_cmd.user_data);
                memset(&_g_uart->current_cmd, 0x00, sizeof(_g_uart->current_cmd));
            } else {
                protocol_result_release(_g_uart->current_cmd.user_data);
                memset(&_g_uart->current_cmd, 0x00, sizeof(_g_uart->current_cmd));
                _g_uart->async_cb(action_id, payload, payload_len, NULL);
            }
        } else {
            protocol_result_release(_g_uart->current_cmd.user_data);
            memset(&_g_uart->current_cmd, 0x00, sizeof(_g_uart->current_cmd));
            _g_uart->async_cb(action_id, payload, payload_len, NULL);
        }
    } else {
        _g_uart->async_cb(action_id, payload, payload_len, NULL);
    }
    #endif

    return ERROR_NONE;
}

static void uart_send_task(void *arg)
{
    uint64_t tick_ms = 0; //joyinside_get_tick_ms();
    while (1) {
        xQueueReceive(_g_uart->uart_tx_queue, &_g_uart->current_cmd, portMAX_DELAY);

        (void)ulTaskNotifyTake(pdTRUE, 0);

        xSemaphoreTake(_g_uart->rsp_lock, portMAX_DELAY);
        _g_uart->waiting_rsp = true;
        xSemaphoreGive(_g_uart->rsp_lock);

        uart_send_frame(&_g_uart->current_cmd);

#if 1
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(_g_uart->current_cmd.timeout_ms)) == 0) {
            uart_cmd_t timeout_cmd = {0};
            if (uart_timeout_claim_rsp(&timeout_cmd)) {
                joyinside_log_err("ACTION 0x%04X TIMEOUT", timeout_cmd.action_id);
                if (timeout_cmd.action_id == PROTOCOL_CMD_WRITE_OTA_START) {
                    free(timeout_cmd.user_data);
                } else {
                    protocol_result_release(timeout_cmd.user_data);
                }
            }
        }
#endif
    }
}

bool uart_transceiver_send(uart_cmd_t *cmd)
{
    if (!_g_uart->uart_tx_queue) 
        return false;

    if (uxQueueSpacesAvailable(_g_uart->uart_tx_queue) == 0) {
        return false;
    }
    if (_g_uart->mode == UART_PROTOCOL_MODE_XMODEM) {
        return false;
    }
    return (xQueueSend(_g_uart->uart_tx_queue, cmd, pdMS_TO_TICKS(1000)) == pdTRUE);
}

// 缓冲区管理函数
static void buffer_init(packet_buffer_t *buf)
{
    memset(buf, 0, sizeof(packet_buffer_t));
}

static uint16_t buffer_available_space(packet_buffer_t *buf)
{
    return PACKET_BUFFER_SIZE - buf->data_len;
}

static uint16_t buffer_data_length(packet_buffer_t *buf)
{
    return buf->data_len;
}

static void buffer_append(packet_buffer_t *buf, const uint8_t *data, uint16_t len)
{
    if (len == 0) return;
    
    uint16_t available = buffer_available_space(buf);
    if (len > available) {
        joyinside_log_warn("Buffer overflow, dropping %d bytes", len - available);
        len = available;
    }
    
    for (uint16_t i = 0; i < len; i++) {
        buf->buffer[buf->write_pos] = data[i];
        buf->write_pos = (buf->write_pos + 1) % PACKET_BUFFER_SIZE;
        buf->data_len++;
    }
}

static uint16_t buffer_peek(packet_buffer_t *buf, uint8_t *data, uint16_t max_len)
{
    uint16_t available = buffer_data_length(buf);
    uint16_t to_read = (max_len < available) ? max_len : available;
    
    uint16_t pos = buf->read_pos;
    for (uint16_t i = 0; i < to_read; i++) {
        data[i] = buf->buffer[pos];
        pos = (pos + 1) % PACKET_BUFFER_SIZE;
    }
    
    return to_read;
}

static void buffer_consume(packet_buffer_t *buf, uint16_t len)
{
    if (len > buf->data_len) {
        len = buf->data_len;
    }
    
    buf->read_pos = (buf->read_pos + len) % PACKET_BUFFER_SIZE;
    buf->data_len -= len;
}

// 查找完整数据包
static int find_complete_packet(packet_buffer_t *buf, uint16_t *packet_len)
{
    uint16_t available = buffer_data_length(buf);
    
    if (available < MIN_PACKET_SIZE) {
        return -1; // 数据不足，等待更多数据
    }
    
    
    // 查找数据包头 "AT" (0x41 0x54)
    for (uint16_t i = 0; i <= available - MIN_PACKET_SIZE; i++) {
        uint8_t header_buf[2];
        uint16_t peek_pos = (buf->read_pos + i) % PACKET_BUFFER_SIZE;
        
        header_buf[0] = buf->buffer[peek_pos];
        header_buf[1] = buf->buffer[(peek_pos + 1) % PACKET_BUFFER_SIZE];
        
        if (header_buf[0] == PROTOCOL_HEADER_0 && header_buf[1] == PROTOCOL_HEADER_1) {
            // 找到可能的包头，检查是否有足够数据读取长度字段
            if (available - i >= 8) { // 至少需要8字节来读取长度字段
                uint8_t version[2];
                version[0] = buf->buffer[(peek_pos + 2) % PACKET_BUFFER_SIZE];
                version[1] = buf->buffer[(peek_pos + 3) % PACKET_BUFFER_SIZE];
                if (version[0] != 0x00 || version[1] != 0x01) {
                    buffer_consume(buf, i + 2);
                    joyinside_log_warn("Discarded %d invalid bytes; version failed", i + 2);
                    return -1;
                }

                // 读取长度字段 (第6-7字节)
                uint16_t len_pos = (peek_pos + 6) % PACKET_BUFFER_SIZE;
                uint16_t payload_len = (buf->buffer[len_pos] << 8) |
                                     buf->buffer[(len_pos + 1) % PACKET_BUFFER_SIZE];
                
                uint16_t total_packet_len = 9 + payload_len; // 8字节头 + payload + 1字节校验
                if (total_packet_len > PACKET_BUFFER_SIZE) {
                    buffer_consume(buf, 9);
                    joyinside_log_warn("Discarded %d invalid bytes before packet", i);
                    continue;
                }
                
                // 检查是否有完整数据包
                if (available - i >= total_packet_len) {
                    if (i > 0) {
                        // 丢弃无效数据
                        buffer_consume(buf, i);
                        joyinside_log_warn("Discarded %d invalid bytes before packet", i);
                    }
                    *packet_len = total_packet_len;
                    return 0; // 找到完整数据包
                } else {
                    joyinside_log_debug("Incomplete i = %d", i);
                    joyinside_log_debug("Incomplete peek_pos:%d", peek_pos);
                    joyinside_log_debug("Incomplete packet(payload_len:%d)", total_packet_len);
                    joyinside_log_warn("Incomplete packet, waiting for more data");
                    return -1; // 数据包不完整，等待更多数据
                }
            } else {
                joyinside_log_err("Insufficient data to read length field");
                return -1; // 数据不足，等待更多数据
            }
        }
    }
    
    // 没找到有效包头，保留最后MIN_PACKET_SIZE-1字节，丢弃其他数据
    if (available > MIN_PACKET_SIZE - 1) {
        uint16_t discard_len = available - (MIN_PACKET_SIZE - 1);
        joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, buf, discard_len);
        buffer_consume(buf, discard_len);
        joyinside_log_warn("Discarded %d bytes, no valid packet header found", discard_len);
    }
    
    return -1;
}

#include "joyinside_common.h"

void uart_init(void)
{
    _g_uart = (uart_t *)heap_caps_malloc(sizeof(uart_t), MALLOC_CAP_SPIRAM);
    if (!_g_uart) {
        joyinside_log_err("OOM at alloc(%d) global uart info in uart init.");
        return;
    }
    memset(_g_uart, 0x00, sizeof(uart_t));

    _g_uart->rsp_lock = xSemaphoreCreateMutex();
    if (_g_uart->rsp_lock == NULL) {
        joyinside_log_err("OOM at create uart rsp lock.");
        esp_restart();
        return;
    }

    _g_uart->waiting_rsp = false;
    _g_uart->async_cb = protocol_async_process;

    uart_config_t uart_config = {
        .baud_rate = UART_BAUD_RATE,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    ESP_ERROR_CHECK(uart_param_config(UART_PORT_NUM, &uart_config));
    ESP_ERROR_CHECK(uart_set_pin(UART_PORT_NUM, UART_TX_PIN, UART_RX_PIN, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(UART_PORT_NUM, UART_RX_BUF_SIZE, UART_TX_BUF_SIZE, 0, NULL, 0));

    joyinside_log_info("UART initialized");
}

// 串口测试数据 41 54 00 02 00 01 00 12 58 46 00 01 23 CB 26 01 00 24 03 08 00 00 00 00 80 C4 D1
// 41 54 00 02 00 01 00 12 58 46 00 01 23 CB 26 01 00 24 23 08 00 00 00 00 84 E8 19
void uart_recvive_task(void *pvParameters)
{
    uint8_t *temp_data = (uint8_t *)heap_caps_malloc(UART_RX_BUF_SIZE, MALLOC_CAP_SPIRAM);
    uint8_t *packet_data = (uint8_t *)heap_caps_malloc(PACKET_BUFFER_SIZE, MALLOC_CAP_SPIRAM);
    uint16_t response_len = 0;

    if (!temp_data || !packet_data) {
        joyinside_log_err("Failed to allocate memory for UART receive task");
        if (temp_data) heap_caps_free(temp_data);
        if (packet_data) heap_caps_free(packet_data);
        joyinside_log_err("UART Task exit; rebooting...");
        esp_restart();
        return;
    }

    // 初始化接收缓冲区
    buffer_init(&_g_uart->rx_buffer);
    
    joyinside_log_info("UART receive task started with buffer management");

    while (1) {
        if (_g_uart->mode == UART_PROTOCOL_MODE_XMODEM) {
            xmodem_transmit_process(xmodem_get_handle_ctx(), xTaskGetTickCount() * portTICK_PERIOD_MS);
            if (xmodem_transmit_state(xmodem_get_handle_ctx()) == XMODEM_TRANSMIT_COMPLETE) {
                joyinside_log_info("xmodem transmit complete");
                uart_exit_xmodem_mode();
                cloud_ota_state_report(NULL, OTA_STATE_SUCCESS, 0, 100);
                vTaskDelay(10 * 1000 / portTICK_PERIOD_MS);
                reset_req_notify_all_timeout(10, false);
            } else if (xmodem_transmit_state(xmodem_get_handle_ctx()) == XMODEM_TRANSMIT_ABOUT_TRANSFER) {
                joyinside_log_info("xmodem transmit failed ");
                uart_exit_xmodem_mode();
                cloud_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_WRITE_FLASH_FAILED, 0);
                vTaskDelay(10 * 1000 / portTICK_PERIOD_MS);
                reset_req_notify_all_timeout(10, false);
            }
            vTaskDelay(10 / portTICK_PERIOD_MS);
            continue;
        } else {
            /* AT协议 */
            // 从UART读取数据到临时缓冲区
            int len = uart_read_bytes(UART_PORT_NUM, temp_data, UART_RX_BUF_SIZE, pdMS_TO_TICKS(20));
            if (len > 0) {
                joyinside_log_debug("Received %d bytes from UART", len);
                joyinside_log_err("Received data: %s", temp_data);
                joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, temp_data, len);
                // 将新数据追加到接收缓冲区
                buffer_append(&_g_uart->rx_buffer, temp_data, len);
                
                // 处理缓冲区中的完整数据包
                uint16_t packet_len = 0;
                while (find_complete_packet(&_g_uart->rx_buffer, &packet_len) == 0) {
                    // 提取完整数据包
                    uint16_t extracted = buffer_peek(&_g_uart->rx_buffer, packet_data, packet_len);
                    if (extracted == packet_len) {
                        joyinside_log_info("Processing complete packet of %d bytes", packet_len);
                        // 处理完整的协议数据包
                        
                        error_code_t err = on_frame_received(packet_data, packet_len);
                        if (err != ERROR_NONE) {
                            joyinside_log_err("Protocol processing failed with error: %d", err);
                        }
                        // 从缓冲区中移除已处理的数据包
                        buffer_consume(&_g_uart->rx_buffer, packet_len);
                    } else {
                        joyinside_log_err("Failed to extract complete packet");
                        break;
                    }
                }
                
                // 检查缓冲区是否接近满载
                if (buffer_available_space(&_g_uart->rx_buffer) < UART_RX_BUF_SIZE) {
                    joyinside_log_warn("Buffer usage high: %d/%d bytes",
                            buffer_data_length(&_g_uart->rx_buffer), PACKET_BUFFER_SIZE);
                    if (buffer_data_length(&_g_uart->rx_buffer) == PACKET_BUFFER_SIZE) {
                        joyinside_log_err("Buffer overflow, dropping data");
                        buffer_init(&_g_uart->rx_buffer);
                    }
                }
            }
        }
    }

    heap_caps_free(temp_data);
    heap_caps_free(packet_data);
    // vTaskDelete(NULL);
    joyinside_log_err("UART Task Exception, rebooting...");
    esp_restart();
}

// ── USB-Serial-JTAG 命令接收 ─────────────────────────────────────────────
// 电脑经原生USB(303A)直接发协议命令: 走与UART1相同的组帧+分发(on_frame_received), 用独立缓冲; 回复仍从UART1出。
static void usj_cmd_recv_task(void *arg)
{
    (void)arg;
    static packet_buffer_t usj_buf;
    uint8_t *rd  = heap_caps_malloc(256, MALLOC_CAP_SPIRAM);
    uint8_t *pkt = heap_caps_malloc(PACKET_BUFFER_SIZE, MALLOC_CAP_SPIRAM);
    if (!rd || !pkt) {
        joyinside_log_err("OOM at usj cmd task");
        if (rd) heap_caps_free(rd);
        if (pkt) heap_caps_free(pkt);
        vTaskDelete(NULL);
        return;
    }
    buffer_init(&usj_buf);
    joyinside_log_info("USB-Serial-JTAG command receiver started");
    uint32_t stale_ticks = 0;   // 缓冲有残留但持续无新字节的计数 (20ms/tick)
    while (1) {
        int len = usb_serial_jtag_read_bytes(rd, 256, pdMS_TO_TICKS(20));
        // US673 串口透传: 桥接期 PC 下发的原生USB字节不按AT组帧, 裸转发给US673(UART2)。
        if (cias_bridge_active()) {
            if (len > 0) cias_bridge_forward_to_us673(rd, len);
            continue;
        }
        if (len <= 0) {
            // 缓冲有半截帧且持续无新字节(~1.5s): 判为中止传输的残留, 冲刷重同步(否则半截帧永久卡住组帧)。
            if (buffer_data_length(&usj_buf) > 0 && ++stale_ticks >= 75) {   // ~1.5s 无新字节
                joyinside_log_warn("USJ stale partial frame, flush & resync");
                buffer_init(&usj_buf);
                stale_ticks = 0;
            }
            continue;
        }
        stale_ticks = 0;
        buffer_append(&usj_buf, rd, len);
        uint16_t packet_len = 0;
        while (find_complete_packet(&usj_buf, &packet_len) == 0) {
            if (buffer_peek(&usj_buf, pkt, packet_len) == packet_len) {
                error_code_t err = on_frame_received(pkt, packet_len);
                if (err != ERROR_NONE)
                    joyinside_log_err("USJ protocol process err: %d", err);
                buffer_consume(&usj_buf, packet_len);
            } else {
                break;
            }
        }
        if (buffer_data_length(&usj_buf) == PACKET_BUFFER_SIZE) {
            joyinside_log_warn("USJ cmd buffer overflow, reset");
            buffer_init(&usj_buf);
        }
    }
}

void uart_handler(void)
{
    #if 0
    _g_uart->uart_tx_queue = xQueueCreate(3, sizeof(uart_cmd_t));
    
    #endif
    StaticQueue_t *queue_buffer = (StaticQueue_t *)heap_caps_malloc(sizeof(StaticQueue_t), MALLOC_CAP_SPIRAM);
    if (!queue_buffer) {
        // 错误处理：内存分配失败
        joyinside_log_err("OOM at alloc queue buffer.");
        return;
    }

    uint8_t *queue_storage = (uint8_t *)heap_caps_malloc((UART_TX_QUEUE_SIZE*sizeof(uart_cmd_t)), MALLOC_CAP_SPIRAM);
    if (!queue_storage) {
        joyinside_log_err("OOM at alloc queue storage.");
    }
    _g_uart->uart_tx_queue = xQueueCreateStatic(UART_TX_QUEUE_SIZE, sizeof(uart_cmd_t), queue_storage, queue_buffer);
    if (_g_uart->uart_tx_queue == NULL) {
        joyinside_log_err("Queue create Failed");
        return ;
    }

    xTaskCreate(uart_recvive_task, "uart_recvive_task", 1024*8, NULL, 2, &s_uart_rx_task);
    //xTaskCreate(uart_send_task, "uart_send_task", 6*1024, NULL, 2, &_g_uart->send_task_handle);
    xTaskCreatePinnedToCoreWithCaps(uart_send_task, "uart_s",
             6 * 1024, NULL, 2, NULL, tskNO_AFFINITY, MALLOC_CAP_SPIRAM);

    // 安装 USB-Serial-JTAG 驱动并起命令接收任务: 电脑经原生USB(303A)直接发协议命令, 免接UART1。
    usb_serial_jtag_driver_config_t usj_cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    // RX缓冲调大到2048B: 默认256B装不下US673烧录DATA整帧(493B), 半截帧会卡死组帧(只影响输入缓冲)。
    usj_cfg.rx_buffer_size = 2048;
    if (usb_serial_jtag_driver_install(&usj_cfg) == ESP_OK) {
        xTaskCreate(usj_cmd_recv_task, "usj_cmd_rx", 1024*6, NULL, 2, &s_usj_rx_task);
    } else {
        joyinside_log_err("usb_serial_jtag driver install failed");
    }
}

/* 待机低功耗: 挂起/恢复 UART1 + USB-JTAG 两个收码任务。
 * 待机期它俩每 20ms 空读超时把 CPU 从 light sleep 唤醒; 挂起后唤醒率骤降、睡眠窗口拉长。
 * 从 app_enter/exit_standby 调用。suspend 时任务或阻塞在各自 read 里(此刻只握驱动 rx_mux,
 * 待机期无人再读这两个口, 不会死锁), FreeRTOS 支持挂起阻塞态任务, resume 后自行重入循环。 */
void uart_handler_rx_suspend(bool suspend)
{
    if (suspend) {
        if (s_uart_rx_task) vTaskSuspend(s_uart_rx_task);
        if (s_usj_rx_task)  vTaskSuspend(s_usj_rx_task);
    } else {
        if (s_uart_rx_task) vTaskResume(s_uart_rx_task);
        if (s_usj_rx_task)  vTaskResume(s_usj_rx_task);
    }
}
