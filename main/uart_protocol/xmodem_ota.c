#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

#include "esp_spiffs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/uart.h"

#include "joyinside_log.h"
#include "joyinside_err.h"

#include "xmodem.h"
#include "xmodem_transmitter.h"



typedef struct {
    int ota_file_fd;
    size_t ota_file_size;
    xmodem_handle_t xmodem;
} xmodem_ota_t;

static int xmodem_uart_write(uint32_t len, uint8_t *data, uint8_t *success);
static int xmodem_uart_read(uint32_t len, uint8_t *data, uint32_t *read_size);
static int xmodem_get_fireware_data(uint32_t offset, uint8_t *buffer, size_t buffer_size);
static int xmodem_is_inbound_empty(void);
static int xmdoem_is_outbound_full(void);

static xmodem_ota_t *_g_xmodem = NULL;

void *xmodem_get_handle_ctx(void)
{
    return _g_xmodem->xmodem;
}

void *xmodem_start(char *fireware_name, size_t fireware_size)
{
    _g_xmodem = (xmodem_ota_t *)malloc(sizeof(xmodem_ota_t));
    if (!_g_xmodem) {
        joyinside_log_err("OOM at malloc xmodem");
        return NULL;
    }
    memset(_g_xmodem, 0, sizeof(xmodem_ota_t));

    _g_xmodem->ota_file_fd = open(fireware_name, O_RDONLY);
    if (_g_xmodem->ota_file_fd < 0) {
        joyinside_log_err("open file %s failed", fireware_name);
        goto xmodem_start_failed;
    }
    _g_xmodem->ota_file_size = fireware_size;

    _g_xmodem->xmodem = xmodem_transmit_create(fireware_size);
    if (!_g_xmodem->xmodem) {
        joyinside_log_err("create xmodem transmitter failed");
        goto xmodem_start_failed;
    }

    xmodem_transmitter_set_callback_write(_g_xmodem->xmodem, xmodem_uart_write);
    xmodem_transmitter_set_callback_read(_g_xmodem->xmodem, xmodem_uart_read);
    xmodem_transmitter_set_callback_get_buffer(_g_xmodem->xmodem, xmodem_get_fireware_data);
    xmodem_transmitter_set_callback_is_inbound_empty(_g_xmodem->xmodem, xmodem_is_inbound_empty);
    xmodem_transmitter_set_callback_is_outbound_full(_g_xmodem->xmodem, xmdoem_is_outbound_full);

    // xTaskCreate(xmodem_transmitter_task, "xmodem_transmitter_task", 2048, xmodem, 5, NULL);
    return _g_xmodem->xmodem;
xmodem_start_failed:
    if (_g_xmodem) {
        if (_g_xmodem->ota_file_fd >= 0) {
            close(_g_xmodem->ota_file_fd);
        }
        free(_g_xmodem);
        _g_xmodem = NULL;
    }
    return NULL;
    
}

int xmodem_stop(void)
{
    if (!_g_xmodem) {
        joyinside_log_err("_g_xmodem is NULL");
        return JOYINSIDE_ERR_INVALID_ARG;
    }

    // close fd
    int ret = close(_g_xmodem->ota_file_fd);
    if (ret < 0) {
        joyinside_log_err("close file failed");
        return JOYINSIDE_ERR_FAIL;
    }
    _g_xmodem->ota_file_fd = -1;

    if (_g_xmodem->xmodem) {
        xmodem_transmit_destory(_g_xmodem->xmodem);
    }

    free(_g_xmodem);
    _g_xmodem = NULL;
    
    return JOYINSIDE_ERR_OK;
}

// void xmodem_transmitter_task(void *arg)
// {
//     xmodem_handle_t xmodem = arg;

//     while (1) {
//         xmodem_transmit_process(xmodem, xTaskGetTickCount() * portTICK_PERIOD_MS);
//         if (xmodem_trannsmit_state(xmodem) == XMODEM_TRANSMIT_COMPLETE) {
//             joyinside_log_info("xmodem transmit complete");
//         }
//         vTaskDelay(10 / portTICK_PERIOD_MS);
//     }
//     vTaskDelete(NULL);
// }

static int xmodem_uart_write(uint32_t len, uint8_t *data, uint8_t *success)
{
    int ret = uart_write_bytes(UART_NUM_1, (const char *)data, len);
    *success = (ret == (int)len);
    return ret;
}

static int xmodem_uart_read(uint32_t len, uint8_t *data, uint32_t *read_size)
{
    int ret = uart_read_bytes(UART_NUM_1, data, len, pdMS_TO_TICKS(10));
    if (ret > 0) {
        *read_size = ret;
        return true;
    }
    *read_size = 0;
    return false;
}

#include <errno.h>
static int xmodem_get_fireware_data(uint32_t offset, uint8_t *buffer, size_t buffer_size)
{
    if (!_g_xmodem) {
        return 0;
    }

    // ssize_t ret = pread(_g_xmodem->ota_file_fd, buffer, buffer_size, (off_t)offset);
    // if (ret < 0) {
    //     joyinside_log_err("pread file failed");
    //     ESP_LOGE("LOG", "pread failed, errno=%d (%s)", errno, strerror(errno));
    //     return JOYINSIDE_ERR_FAIL;
    // }
    off_t pos = lseek(_g_xmodem->ota_file_fd, (off_t)offset, SEEK_SET);
    if (pos < 0) {
        joyinside_log_err("lseek failed, errno=%d (%s)", errno, strerror(errno));
        return 0;
    }

    ssize_t ret = read(_g_xmodem->ota_file_fd, buffer, buffer_size);
    if (ret < 0) {
        joyinside_log_err("read failed, errno=%d (%s)", errno, strerror(errno));
        return 0;
    }

    if ((size_t)ret < buffer_size) {
        memset(buffer + ret, 0x1A, buffer_size - ret);
    }

    return buffer_size;
    
}

static int xmodem_is_inbound_empty(void)
{
    size_t size = 0;
    uart_get_buffered_data_len(UART_NUM_1, &size);
    return size == 0;
}

static int xmdoem_is_outbound_full(void)
{
    return false;
}