/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/uart.h"

#include "hal_log.h"

#include "xmodem.h"
#include "xmodem_transmitter.h"


#define DEMO_UART               UART_NUM_1
#define DEMO_UART_TX_PIN        GPIO_NUM_17
#define DEMO_UART_RX_PIN        GPIO_NUM_18
#define DEMO_UART_BAUDRATE      115200

#define XMODEM_TASK_STACK       4096
#define XMODEM_TASK_PRIORITY    10


static uint8_t xmodem_uart_write(uint32_t len, uint8_t *data, uint8_t *success)
{
    int ret = uart_write_bytes(DEMO_UART, (const char *)data, len);
    *success = (ret == (int)len);
    return *success;
}

static uint8_t xmodem_uart_read(uint32_t len, uint8_t *data, uint32_t *read_size)
{
    int ret = uart_read_bytes(DEMO_UART, data, len, 0);
    if (ret > 0) {
        *read_size = ret;
        return true;
    }
    *read_size = 0;
    return false;
}

static uint8_t xmodem_get_fireware_data(uint32_t offset, uint8_t *buffer, size_t buffer_size);
{
    memcpy(buffer, &demo_image[offset], XMODEM_BLOCK_SIZE);
}

static uint8_t xmodem_is_inbound_empty(void)
{
    size_t size = 0;
    uart_get_buffered_data_len(UART_NUM_1, &size);
    return size == 0;
}

static uint8_t xmodem_is_outbound_full(void)
{
    return false;
}

static void xmodem_sender_task(void *arg)
{
    uint32_t now_ms;

    xmodem_transmitter_set_callback_write(xmodem_uart_write);
    xmodem_transmitter_set_callback_read(xmodem_uart_read);
    xmodem_transmitter_set_callback_get_buffer(xmodem_get_fireware_data);
    xmodem_transmitter_set_callback_is_inbound_empty(xmodem_is_inbound_empty);
    xmodem_transmitter_set_callback_is_outbound_full(xmodem_is_outbound_full);

#define SIZE_OF_IMAGE 1024
    if (!xmodem_transmit_init(SIZE_OF_IMAGE)) {
        hal_log_err("XMODEM init failed");
        vTaskDelete(NULL);
        return;
    }

    hal_log_info("XMODEM sender started");
    hal_log_info("Waiting for receiver (XMODEM-CRC)...");

    while (1) {
        now_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
        xmodem_transmit_process(now_ms);

        if (xmodem_transmit_state() == XMODEM_TRANSMIT_COMPLETE) {
            hal_log_info("XMODEM transfer complete");
            break;
        }

        vTaskDelay(pdMS_TO_TICK(10));
    }

    xmodem_transmitter_cleanup();
    hal_log_info("XMODEM sender exit");

    vTaskDelete(NULL);
}

static void demo_uart_init(void)
{
    uart_config_t cfg = {
        .baud_rate = DEMO_UART_BAUDRATE,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_APB,
    };

    uart_driver_install(DEMO_UART, 2048, 2048, 0, NULL, 0);
    uart_param_config(DEMO_UART, &cfg);
    uart_set_pin(DEMO_UART,
                 DEMO_UART_TX_PIN,
                 DEMO_UART_RX_PIN,
                 UART_PIN_NO_CHANGE,
                 UART_PIN_NO_CHANGE);
}

void app_main(void)
{

    demo_uart_init();

    xTaskCreate(
        xmodem_sender_task,
        "xmodem_sender",
        XMODEM_TASK_STACK,
        NULL,
        XMODEM_TASK_PRIORITY,
        NULL
    );
}
