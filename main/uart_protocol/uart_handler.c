#include "driver/uart.h"
#include "driver/gpio.h"
#include <string.h>

#include "hal_log.h"
#include "dev_info.h"
#include "ac_protocol.h"

#define UART_PORT_NUM           UART_NUM_1
#define UART_BAUD_RATE          115200
#define UART_RX_BUF_SIZE        256
#define UART_TX_BUF_SIZE        256

// 数据包缓冲区管理
#define PACKET_BUFFER_SIZE      512
#define SMALLEST_PACKET_SIZE    9
#define PROTOCOL_HEADER_0       0x41  // 'A'
#define PROTOCOL_HEADER_1       0x54  // 'T'

#define UART_TX_PIN         GPIO_NUM_4
#define UART_RX_PIN         GPIO_NUM_5

#define UART_STANDBY_BAUD_ENABLE_IO         GPIO_NUM_10
#define UART_STANDBY_BAUD_RATE  9600


// 数据包缓冲区结构
typedef struct {
    uint8_t buffer[PACKET_BUFFER_SIZE];
    uint16_t write_pos;
    uint16_t read_pos;
    uint16_t data_len;
} packet_buffer_t;

static packet_buffer_t rx_buffer = {0};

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
        hal_log_warn("Buffer overflow, dropping %d bytes", len - available);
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
    
    if (available < SMALLEST_PACKET_SIZE) {
        return -1; // 数据不足，等待更多数据
    }
    
    // 查找数据包头 "AT" (0x41 0x54)
    for (uint16_t i = 0; i <= available - SMALLEST_PACKET_SIZE; i++) {
        uint8_t header_buf[2];
        uint16_t peek_pos = (buf->read_pos + i) % PACKET_BUFFER_SIZE;
        
        header_buf[0] = buf->buffer[peek_pos];
        header_buf[1] = buf->buffer[(peek_pos + 1) % PACKET_BUFFER_SIZE];
        
        if (header_buf[0] == PROTOCOL_HEADER_0 && header_buf[1] == PROTOCOL_HEADER_1) {
            // 找到可能的包头，检查是否有足够数据读取长度字段
            if (available - i >= 8) { // 至少需要8字节来读取长度字段
                // 读取长度字段 (第6-7字节)
                uint16_t len_pos = (peek_pos + 6) % PACKET_BUFFER_SIZE;
                uint16_t payload_len = (buf->buffer[len_pos] << 8) |
                                     buf->buffer[(len_pos + 1) % PACKET_BUFFER_SIZE];
                
                uint16_t total_packet_len = SMALLEST_PACKET_SIZE + payload_len; // 8字节头 + payload + 1字节校验
                
                if (total_packet_len > PACKET_BUFFER_SIZE) {
                    buffer_consume(buf, SMALLEST_PACKET_SIZE);
                    continue;
                }

                // 检查是否有完整数据包
                if (available - i >= total_packet_len) {
                    if (i > 0) {
                        // 丢弃无效数据
                        buffer_consume(buf, i);
                        hal_log_warn("Discarded %d invalid bytes before packet", i);
                    }
                    *packet_len = total_packet_len;
                    return 0; // 找到完整数据包
                } else {
                    hal_log_warn("Incomplete packet, waiting for more data");
                    return -1; // 数据包不完整，等待更多数据
                }
            } else {
                hal_log_err("Insufficient data to read length field");
                return -1; // 数据不足，等待更多数据
            }
        }
    }
    
    // 没找到有效包头，保留最后SMALLEST_PACKET_SIZE-1字节，丢弃其他数据
    if (available > SMALLEST_PACKET_SIZE - 1) {
        uint16_t discard_len = available - (SMALLEST_PACKET_SIZE - 1);
        hal_log_hex_err(buf, discard_len);
        buffer_consume(buf, discard_len);
        hal_log_warn("Discarded %d bytes, no valid packet header found", discard_len);
    }
    
    return -1;
}

void uart_test_send_data(const uint8_t *data, uint16_t length)
{
    uart_write_bytes(UART_PORT_NUM, (const char *)data, length);
}

static void uart_send_data(const uint8_t *data, uint16_t length) 
{
    uart_write_bytes(UART_PORT_NUM, (const char *)data, length);
}

int gpio_init_and_read(gpio_num_t gpio, bool pullup)
{
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = pullup ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
        .pull_down_en = pullup ? GPIO_PULLDOWN_DISABLE : GPIO_PULLDOWN_ENABLE,
    };

    gpio_config(&cfg);

    vTaskDelay(pdMS_TO_TICKS(10));
    return gpio_get_level(gpio);
}

void uart_init(void)
{
    int standby_baud_enable = gpio_init_and_read(UART_STANDBY_BAUD_ENABLE_IO, true);

    int baud_rate = UART_BAUD_RATE;
    if (!standby_baud_enable) {
        baud_rate = UART_STANDBY_BAUD_RATE;
    }

    uart_config_t uart_config = {
        .baud_rate = baud_rate,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    ESP_ERROR_CHECK(uart_param_config(UART_PORT_NUM, &uart_config));
    ESP_ERROR_CHECK(uart_set_pin(UART_PORT_NUM, UART_TX_PIN, UART_RX_PIN, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(UART_PORT_NUM, UART_RX_BUF_SIZE, UART_TX_BUF_SIZE, 0, NULL, 0));

    register_uart_send_callback(uart_send_data);
    hal_log_info("UART initialized");
}

static inline int header_check(uint8_t  *header)
{
    if ((header[0] == 'A') && (header[1] == 'T'))
        return 0;
    return -1;
}

// 串口测试数据 41 54 00 02 00 01 00 12 58 46 00 01 23 CB 26 01 00 24 03 08 00 00 00 00 80 C4 D1
// 41 54 00 02 00 01 00 12 58 46 00 01 23 CB 26 01 00 24 23 08 00 00 00 00 84 E8 19
void uart_recvive_task(void *pvParameters)
{
    uint8_t *temp_data = (uint8_t *)malloc(UART_RX_BUF_SIZE);
    uint8_t *packet_data = (uint8_t *)malloc(PACKET_BUFFER_SIZE);
    uint16_t response_len = 0;

    if (!temp_data || !packet_data) {
        hal_log_err("Failed to allocate memory for UART receive task");
        if (temp_data) free(temp_data);
        if (packet_data) free(packet_data);
        vTaskDelete(NULL);
        return;
    }

    // 初始化接收缓冲区
    buffer_init(&rx_buffer);
    
    hal_log_info("UART receive task started with buffer management");

    while (1) {
        // 从UART读取数据到临时缓冲区
        int len = uart_read_bytes(UART_PORT_NUM, temp_data, UART_RX_BUF_SIZE, pdMS_TO_TICKS(20));
        if (len > 0) {
            hal_log_debug("Received %d bytes from UART", len);
            // 将新数据追加到接收缓冲区
            buffer_append(&rx_buffer, temp_data, len);
            
            // 处理缓冲区中的完整数据包
            uint16_t packet_len = 0;
            while (find_complete_packet(&rx_buffer, &packet_len) == 0) {
                // 提取完整数据包
                uint16_t extracted = buffer_peek(&rx_buffer, packet_data, packet_len);
                if (extracted == packet_len) {
                    hal_log_info("Processing complete packet of %d bytes", packet_len);
                    // 处理完整的协议数据包
                    error_code_t result = ac_process_data(packet_data, packet_len);
                    
                    if (result == ERROR_NONE) {
                        // hal_log_info("Protocol data processed successfully");
                    } else {
                        hal_log_err("Protocol processing failed with error: %d", result);
                    }
                    
                    // 从缓冲区中移除已处理的数据包
                    buffer_consume(&rx_buffer, packet_len);
                } else {
                    hal_log_err("Failed to extract complete packet");
                    break;
                }
            }
            
            // 检查缓冲区是否接近满载
            if (buffer_available_space(&rx_buffer) < UART_RX_BUF_SIZE) {
                hal_log_warn("Buffer usage high: %d/%d bytes",
                           buffer_data_length(&rx_buffer), PACKET_BUFFER_SIZE);

                hal_log_hex_err(rx_buffer.buffer, rx_buffer.data_len);
                if (buffer_data_length(&rx_buffer) == PACKET_BUFFER_SIZE) {
                    hal_log_err("Buffer overflow, dropping data");
                    buffer_init(&rx_buffer);
                }
            }
        }
    }

    free(temp_data);
    free(packet_data);
    vTaskDelete(NULL);
}

void uart_recive_handler(void)
{
    xTaskCreate(uart_recvive_task, "uart_recvive_task", 4096, NULL, 5, NULL);
}

