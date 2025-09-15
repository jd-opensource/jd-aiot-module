#include "driver/uart.h"
#include "driver/gpio.h"

#include "air_controller.h"
#include "hal_log.h"
#include "dev_info.h"


#define UART_PORT_NUM       UART_NUM_1
#define UART_BAUD_RATE      115200
#define UART_RX_BUF_SIZE    1024
#define UART_TX_BUF_SIZE    1024


#define UART_TX_PIN         GPIO_NUM_4
#define UART_RX_PIN         GPIO_NUM_5


static void uart_send_data(const uint8_t *data, uint16_t length) {
    uart_write_bytes(UART_PORT_NUM, (const char *)data, length);
}

void uart_init(void)
{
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

    register_uart_send_callback(uart_send_data);
    hal_log_info("UART initialized");
}
// 41 54 00 02 00 01 00 12 58 46 00 01 23 CB 26 01 00 24 03 08 00 00 00 00 80 C4 D1
void uart_recvive_task(void *pvParameters)
{
    uint8_t *data = (uint8_t *)malloc(UART_RX_BUF_SIZE + 1);
    uint8_t *response = (uint8_t *)malloc(UART_RX_BUF_SIZE);
    uint16_t response_len = 0;

    if (!data || !response) {
        hal_log_err("Failed to allocate memory for UART receive task");
        if (data) free(data);
        if (response) free(response);
        vTaskDelete(NULL);
        return;
    }

    hal_log_info("UART receive task started");

    while (1) {
        int len = uart_read_bytes(UART_PORT_NUM, data, UART_RX_BUF_SIZE, pdMS_TO_TICKS(20));
        if (len > 0) {
            hal_log_info("Received %d bytes from UART", len);
            
            // 处理接收到的协议数据
            error_code_t result = ac_process_data(data, len, response, &response_len);
            
            if (result == ERROR_NONE) {
                hal_log_info("Protocol data processed successfully");
            } else {
                hal_log_err("Protocol processing failed with error: %d", result);
            }
        }
    }

    free(data);
    free(response);
    vTaskDelete(NULL);
}

void uart_recive_handler(void)
{
    uart_init();
    xTaskCreate(uart_recvive_task, "uart_recvive_task", 4096, NULL, 5, NULL);
}

