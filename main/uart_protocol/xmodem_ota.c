/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

﻿#include <stdio.h>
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
#include "joyinside_common.h"
#include "protocol.h"
#include "uart_handler.h"
#include "dev_info.h"

#include "object_model.h"

#include "xmodem.h"
#include "xmodem_transmitter.h"
#include "xmodem_ota.h"
#include "resource_download.h"


#include <assert.h>
#include <strings.h>
#include "freertos/semphr.h"
#include "freertos/event_groups.h"
#include "mbedtls/md5.h"
#include "esp_heap_caps.h"
#include "hal_http.h"
#include "ota.h"
#include "ota_message.h"
#include "cloud.h"


#define XMODEM_HTTP_MAX_RETRY           (8)
#define XMODEM_BUF_DEFAULT_SIZE         (16 * 1024)
#define XMODEM_HTTP_WAIT_TIMEOUT_MS     (10000)


#define EVT_HTTP_DONE                   (1 << 0)
#define EVT_HTTP_ERROR                  (1 << 1)

typedef struct {
    TaskHandle_t xmodem_thread;
    TaskHandle_t http_thread;
    char *url;
    int opt_port;

    int img_size;        /* 实际固件大小（HTTP Content-Length） */
    int padded_size;     /* 按 XMODEM_BLOCK_SIZE 对齐后的大小 */
    int download_size;   /* 已通过 get_data 输出给 xmodem 的字节数 */
    int http_recv_size;  /* HTTP 回调已写入环形缓冲区的总字节数 */
    int last_report_percent;
    void *usr_data;
    char *expected_md5;
    mbedtls_md5_context md5_ctx;
    bool md5_initialized;

    uint8_t *recv_buf;
    int recv_buf_size;
    int recv_buf_write_pos;
    int recv_buf_read_pos;
    SemaphoreHandle_t buf_mutex;
    SemaphoreHandle_t data_ready;
    SemaphoreHandle_t space_ready;  /* 有空间可写*/

    EventGroupHandle_t evt_group;

    bool stop_flag;
    int  http_ret;           /* hal_http_download 返回值*/

    int ota_file_fd;
    size_t ota_file_size;
    xmodem_handle_t xmodem;
} xmodem_serial_net_t;

static xmodem_serial_net_t *_g_xmodem_serial_net = NULL;


static int xmodem_uart_write(uint32_t len, uint8_t *data, uint8_t *success);
static int xmodem_uart_read(uint32_t len, uint8_t *data, uint32_t *read_size);
static int xmodem_get_fireware_data(uint32_t offset, uint8_t *buffer, size_t buffer_size);
static int xmodem_is_inbound_empty(void);
static int xmdoem_is_outbound_full(void);


void *xmodem_get_handle_ctx(void)
{
    if (!_g_xmodem_serial_net) {
        return NULL;
    }
    return _g_xmodem_serial_net->xmodem;
}

/* ---- xmodem 文件传输线程 ----
 * 从本地文件读取固件并通过 xmodem 传输，含进度上报 */
static void xmodem_file_transmit_thread(void *p)
{
    (void)p;
    bool transmit_success = false;

    if (!_g_xmodem_serial_net || !_g_xmodem_serial_net->xmodem) {
        joyinside_log_err("xmodem_file_transmit_thread: not initialized");
        goto file_xmodem_exit;
    }

    size_t total_size = _g_xmodem_serial_net->ota_file_size;
    int last_report_percent = 0;

    while (1) {
        xmodem_transmit_process(_g_xmodem_serial_net->xmodem, xTaskGetTickCount() * portTICK_PERIOD_MS);
        xmodem_transmit_status_t st = xmodem_transmit_state(_g_xmodem_serial_net->xmodem);

        if (st == XMODEM_TRANSMIT_COMPLETE) {
            joyinside_log_info("xmodem file transmit complete");
            transmit_success = true;
            break;
        } else if (st == XMODEM_TRANSMIT_ABOUT_TRANSFER) {
            joyinside_log_err("xmodem file transmit aborted");
            break;
        }

        if (st == XMODEM_TRANSMIT_WAIT_FOR_C_ACK ||
            st == XMODEM_TRANSMIT_WAIT_FOR_C ||
            st == XMODEM_TRANSMIT_WAIT_FOR_EOT_ACK ||
            st == XMODEM_TRANSMIT_WAIT_FOR_ETB_ACK) {
            if (total_size > 0) {
                int fd_pos = (int)lseek(_g_xmodem_serial_net->ota_file_fd, 0, SEEK_CUR);
                if (fd_pos > 0) {
                    int percent = fd_pos * 100 / (int)total_size;
                    if (percent > 99) percent = 99;
                    if (percent - last_report_percent >= 5) {
                        last_report_percent = percent;
                        cloud_ota_state_report(NULL, OTA_STATE_IN_PROGRESS, 0, percent);
                    }
                }
            }
            taskYIELD();
        } else {
            taskYIELD();
        }
    }

file_xmodem_exit:
    uart_exit_xmodem_mode();
    if (transmit_success) {
        cloud_ota_state_report(NULL, OTA_STATE_SUCCESS, 0, 100);
    } else {
        cloud_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_WRITE_FLASH_FAILED, 0);
    }
    vTaskDelay(pdMS_TO_TICKS(10000));
    reset_req_notify_all_timeout(10);

    vTaskDeleteWithCaps(NULL);
}

void *xmodem_start(char *fireware_path, size_t fireware_size)
{
    if (_g_xmodem_serial_net) {
        joyinside_log_warn("xmodem has been actived");
        return _g_xmodem_serial_net->xmodem;
    }
    _g_xmodem_serial_net = (xmodem_serial_net_t *)malloc(sizeof(xmodem_serial_net_t));
    if (!_g_xmodem_serial_net) {
        joyinside_log_err("OOM at malloc xmodem");
        return NULL;
    }
    memset(_g_xmodem_serial_net, 0, sizeof(xmodem_serial_net_t));

    _g_xmodem_serial_net->ota_file_fd = open(fireware_path, O_RDONLY);
    if (_g_xmodem_serial_net->ota_file_fd < 0) {
        joyinside_log_err("open file %s failed", fireware_path);
        goto xmodem_start_failed;
    }
    size_t mod_num = fireware_size % XMODEM_BLOCK_SIZE;
    _g_xmodem_serial_net->ota_file_size = fireware_size + XMODEM_BLOCK_SIZE - mod_num;

    _g_xmodem_serial_net->xmodem = xmodem_transmit_create(XMODEM_TYPE_128, _g_xmodem_serial_net->ota_file_size);
    if (!_g_xmodem_serial_net->xmodem) {
        joyinside_log_err("create xmodem transmitter failed");
        goto xmodem_start_failed;
    }

    xmodem_transmitter_set_callback_write(_g_xmodem_serial_net->xmodem, xmodem_uart_write);
    xmodem_transmitter_set_callback_read(_g_xmodem_serial_net->xmodem, xmodem_uart_read);
    xmodem_transmitter_set_callback_get_buffer(_g_xmodem_serial_net->xmodem, xmodem_get_fireware_data);
    xmodem_transmitter_set_callback_is_inbound_empty(_g_xmodem_serial_net->xmodem, xmodem_is_inbound_empty);
    xmodem_transmitter_set_callback_is_outbound_full(_g_xmodem_serial_net->xmodem, xmdoem_is_outbound_full);

    TaskHandle_t xmodem_handle = NULL;
    BaseType_t xret = xTaskCreatePinnedToCoreWithCaps(xmodem_file_transmit_thread, "xmodem_file_tx",
                                                      4096, NULL, 1, &xmodem_handle,
                                                      tskNO_AFFINITY, MALLOC_CAP_SPIRAM);
    if (xret != pdPASS || xmodem_handle == NULL) {
        joyinside_log_err("create xmodem_file_tx task failed");
        goto xmodem_start_failed;
    }
    _g_xmodem_serial_net->xmodem_thread = xmodem_handle;

    return _g_xmodem_serial_net->xmodem;
xmodem_start_failed:
    if (_g_xmodem_serial_net) {
        if (_g_xmodem_serial_net->ota_file_fd >= 0) {
            close(_g_xmodem_serial_net->ota_file_fd);
        }
        free(_g_xmodem_serial_net);
        _g_xmodem_serial_net = NULL;
    }
    return NULL;
    
}

int xmodem_stop(void)
{
    if (!_g_xmodem_serial_net) {
        joyinside_log_err("_g_xmodem_serial_net is NULL");
        return JOYINSIDE_ERR_INVALID_ARG;
    }

    // close fd
    int ret = close(_g_xmodem_serial_net->ota_file_fd);
    if (ret < 0) {
        joyinside_log_err("close file failed");
        return JOYINSIDE_ERR_FAIL;
    }
    _g_xmodem_serial_net->ota_file_fd = -1;

    if (_g_xmodem_serial_net->xmodem) {
        xmodem_transmit_destory(_g_xmodem_serial_net->xmodem);
    }

    free(_g_xmodem_serial_net);
    _g_xmodem_serial_net = NULL;
    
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
    int ret = uart_read_bytes(UART_NUM_1, data, len, pdMS_TO_TICKS(50));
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
    if (!_g_xmodem_serial_net) {
        return 0;
    }

    off_t pos = lseek(_g_xmodem_serial_net->ota_file_fd, (off_t)offset, SEEK_SET);
    if (pos < 0) {
        joyinside_log_err("lseek failed, errno=%d (%s)", errno, strerror(errno));
        return 0;
    }

    ssize_t ret = read(_g_xmodem_serial_net->ota_file_fd, buffer, buffer_size);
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

static void protocol_write_ota_start_rsp(uint8_t *data, uint16_t len, void *user_data)
{
    if (user_data == NULL) {
        joyinside_log_err("user_data is NULL");
        return;
    }
    xiot_ota_param_t *param = (xiot_ota_param_t *)user_data;
    uint8_t result = data[0];
    if (result == 0) {
        joyinside_log_info("protocol_write_ota_start_rsp: start ota success");
        // int ret = uart_enter_xmodem_mode(param->fireware_path, param->fireware_size);
        // if (ret != JOYINSIDE_ERR_OK) {
        //     joyinside_log_err("enter xmodem mode failed");
        //     // 重试处理
        // }
    } else {
        joyinside_log_info("protocol_write_ota_start_rsp: ota busy");
    }

    heap_caps_free(user_data);
}

#define PROTOCOL_PROP_OTA_START_RSP_TIMEOUT_MS      (400)
int xmodem_ota_start_at_protocol(void *user_data)
{
    if (user_data == NULL) {
        joyinside_log_err("user_data is NULL");
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    xiot_ota_param_t *param = (xiot_ota_param_t *)user_data;
    uint16_t offset = 0;
    uint8_t payload[128] = {0};
    PAYLOAD_SET_UINT32(payload, offset, param->fireware_size);
    uint8_t str_len = strlen(param->version);
    payload[offset++] = str_len;
    memcpy((payload + offset), param->version, str_len);
    offset += str_len;

    PAYLOAD_SET_UINT32(payload, offset, param->crc32);

    memcpy((payload + offset), param->md5, XMODEM_OTA_MD5_MAX_LEN);
    offset += XMODEM_OTA_MD5_MAX_LEN;

    uart_protocol_send(PROTOCOL_CMD_WRITE_OTA_START,
                        PROTOCOL_CMD_WRITE_OTA_START_RSP,
                        payload,
                        offset,
                        PROTOCOL_PROP_OTA_START_RSP_TIMEOUT_MS,
                        protocol_write_ota_start_rsp,
                        user_data);
    return JOYINSIDE_ERR_OK;
}


int xiot_check_ota_message(xiot_props_t *p, xiot_ota_param_t *param)
{
    for (int i = 0; i < p->prop_cnt; i++) {
        if (p->infos[i].piid == SRV_OTA_PROP_FIRE_VERSION_ID) { 
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                joyinside_log_err("piid(%d)->firm_ver val_type(%d) not string", SRV_OTA_PROP_FIRE_VERSION_ID, p->vals[i].type);
                return -1;
            }
            strncpy(param->version, p->vals[i].s, sizeof(param->version) - 1);
            param->version[XMODEM_OTA_VERSION_MAX_LEN] = '\0';
        } else if (p->infos[i].piid == SRV_OTA_PROP_MD5_ID) { 
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                joyinside_log_err("piid(%d)->md5 val_type(%d) not string", SRV_OTA_PROP_MD5_ID, p->vals[i].type);
            }
            strncpy(param->md5, p->vals[i].s, sizeof(param->md5) - 1);
            param->md5[XMODEM_OTA_MD5_MAX_LEN] = '\0';
        } else if (p->infos[i].piid == SRV_OTA_PROP_FIRE_URL_ID) { 
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                joyinside_log_err("piid(%d)->firm_url val_type(%d) not string", SRV_OTA_PROP_FIRE_URL_ID, p->vals[i].type);
                return -1;
            }
            strncpy(param->url, p->vals[i].s, sizeof(param->url) - 1);
            param->url[XMODEM_OTA_URL_MAX_LEN] = '\0';
        } else if (p->infos[i].piid == SRV_OTA_PROP_FIRE_TYPE_ID) { 
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                joyinside_log_err("piid(%d)->type val_type(%d) not string", SRV_OTA_PROP_FIRE_TYPE_ID, p->vals[i].type);
                return -1;
            }
            strncpy(param->type, p->vals[i].s, sizeof(param->type) - 1);
            param->type[XMODEM_OTA_TYPE_MAX_LEN] = '\0';
        } else if (p->infos[i].piid == SRV_OTA_PROP_FILE_SIZE_ID) { 
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_INT32) {
                joyinside_log_err("piid(%d)->size val_type(%d) not int32", SRV_OTA_PROP_FILE_SIZE_ID, p->vals[i].type);
                return -1;
            }
            param->fireware_size = p->vals[i].i;
        } else if (p->infos[i].piid == SRV_OTA_PROP_SHA256_ID) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                joyinside_log_err("piid(%d)->sha256 val_type(%d) not string", SRV_OTA_PROP_SHA256_ID, p->vals[i].type);
                return -1;
            }
            strncpy(param->sha256, p->vals[i].s, sizeof(param->sha256) - 1);
            param->sha256[XMODEM_OTA_SHA256_MAX_LEN] = '\0';
        }
    }
    return 0;
}


static int xmodem_serial_net_get_data(uint32_t offset, uint8_t *buffer, size_t buffer_size);
static int xmodem_serial_net_is_inbound_empty(void);
static int xmodem_serial_net_is_outbound_full(void);
static void xmodem_serial_net_xmodem_thread(void *p);
static void xmodem_serial_net_http_thread(void *p);
static void xmodem_serial_net_cleanup(void);

static inline int buf_available(void)
{
    int avail = _g_xmodem_serial_net->recv_buf_write_pos - _g_xmodem_serial_net->recv_buf_read_pos;
    if (avail < 0) avail += _g_xmodem_serial_net->recv_buf_size;
    return avail;
}
static inline int buf_free_space(void)
{
    return _g_xmodem_serial_net->recv_buf_size - 1 - buf_available();
}
static int xmodem_verify_md5_checksum(void)
{
    if (!_g_xmodem_serial_net || !_g_xmodem_serial_net->md5_initialized ||
        !_g_xmodem_serial_net->expected_md5) {
        joyinside_log_info("MD5 verification skipped (no expected MD5)");
        return 0; // 跳过校验
    }
    
    unsigned char calculated_md5[16];
    char calculated_md5_str[33] = {0};
    
    mbedtls_md5_finish(&_g_xmodem_serial_net->md5_ctx, calculated_md5);
    mbedtls_md5_free(&_g_xmodem_serial_net->md5_ctx);
    _g_xmodem_serial_net->md5_initialized = false;
    
    for (int i = 0; i < 16; i++) {
        sprintf(calculated_md5_str + (i * 2), "%02x", calculated_md5[i]);
    }
    
    joyinside_log_info("Expected MD5: %s", _g_xmodem_serial_net->expected_md5);
    joyinside_log_info("Calculated MD5: %s", calculated_md5_str);
    
    if (strcasecmp(_g_xmodem_serial_net->expected_md5, calculated_md5_str) == 0) {
        joyinside_log_info("MD5 verification passed");
        // uart_exit_xmodem_mode();
        return 0;
    } else {
        joyinside_log_err("MD5 verification failed");
        return -1;
    }
}

/* ---- hal_http_download 回调函数 ----
 * 在 HTTP 下载线程中被调用，将收到的数据写入共享环形缓冲区 */
static int http_download_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    (void)param;

    if (!_g_xmodem_serial_net || _g_xmodem_serial_net->stop_flag) {
        return -1;
    }

    if (_g_xmodem_serial_net->img_size == 0 && content_length > 0) {
        if (offset > 0) {
            _g_xmodem_serial_net->img_size = offset + content_length;
        } else {
            _g_xmodem_serial_net->img_size = content_length;
        }
        joyinside_log_info("HTTP img_size = %d (offset=%d, content_length=%d)",
                           _g_xmodem_serial_net->img_size, offset, content_length);
    }

    if (offset > 0 && offset != _g_xmodem_serial_net->http_recv_size) {
        joyinside_log_err("Resume offset mismatch: expected %d, got %d",
                          _g_xmodem_serial_net->http_recv_size, offset);
        return -1;
    }

    int written = 0;
    while (written < len && !_g_xmodem_serial_net->stop_flag) {
        if (xSemaphoreTake(_g_xmodem_serial_net->space_ready,
                           pdMS_TO_TICKS(XMODEM_HTTP_WAIT_TIMEOUT_MS)) != pdTRUE) {
            if (_g_xmodem_serial_net->stop_flag) return -1;
            continue;
        }

        xSemaphoreTake(_g_xmodem_serial_net->buf_mutex, portMAX_DELAY);
        int free_space = buf_free_space();
        if (free_space <= 0) {
            joyinside_log_warn("free_space <= 0 %d", free_space);
            vTaskDelay(1000 / portTICK_PERIOD_MS);
            xSemaphoreGive(_g_xmodem_serial_net->buf_mutex);
            continue;
        }

        int to_write = len - written;
        if (to_write > free_space) to_write = free_space;

        int wp = _g_xmodem_serial_net->recv_buf_write_pos;
        int buf_size = _g_xmodem_serial_net->recv_buf_size;

        int first_chunk = buf_size - wp;
        if (first_chunk >= to_write) {
            memcpy(_g_xmodem_serial_net->recv_buf + wp, buf + written, to_write);
        } else {
            memcpy(_g_xmodem_serial_net->recv_buf + wp, buf + written, first_chunk);
            memcpy(_g_xmodem_serial_net->recv_buf, buf + written + first_chunk, to_write - first_chunk);
        }
        _g_xmodem_serial_net->recv_buf_write_pos = (wp + to_write) % buf_size;
        written += to_write;

        xSemaphoreGive(_g_xmodem_serial_net->buf_mutex);

        xSemaphoreGive(_g_xmodem_serial_net->data_ready);
    }

    if (!_g_xmodem_serial_net->stop_flag) {
        _g_xmodem_serial_net->http_recv_size += written;
    }

    return _g_xmodem_serial_net->stop_flag ? -1 : 0;
}

/* ---- xmodem get_data 回调 ----
 * 从环形缓冲区中读取数据提供给 xmodem 传输 */
static int xmodem_serial_net_get_data(uint32_t offset, uint8_t *buffer, size_t buffer_size)
{
    (void)offset;

    if (!_g_xmodem_serial_net || _g_xmodem_serial_net->stop_flag) {
        return 0;
    }

    int copied = 0;
    while ((size_t)copied < buffer_size && !_g_xmodem_serial_net->stop_flag) {
        xSemaphoreTake(_g_xmodem_serial_net->buf_mutex, portMAX_DELAY);
        int available = buf_available();
        xSemaphoreGive(_g_xmodem_serial_net->buf_mutex);

        if (available > 0) {
            xSemaphoreTake(_g_xmodem_serial_net->buf_mutex, portMAX_DELAY);
            available = buf_available();
            if (available <= 0) {
                xSemaphoreGive(_g_xmodem_serial_net->buf_mutex);
                continue;
            }

            int to_read = (int)buffer_size - copied;
            if (to_read > available) to_read = available;

            int rp = _g_xmodem_serial_net->recv_buf_read_pos;
            int buf_size = _g_xmodem_serial_net->recv_buf_size;

            int first_chunk = buf_size - rp;
            if (first_chunk >= to_read) {
                memcpy(buffer + copied, _g_xmodem_serial_net->recv_buf + rp, to_read);
            } else {
                memcpy(buffer + copied, _g_xmodem_serial_net->recv_buf + rp, first_chunk);
                memcpy(buffer + copied + first_chunk, _g_xmodem_serial_net->recv_buf, to_read - first_chunk);
            }
            _g_xmodem_serial_net->recv_buf_read_pos = (rp + to_read) % buf_size;
            copied += to_read;

            xSemaphoreGive(_g_xmodem_serial_net->buf_mutex);

            xSemaphoreGive(_g_xmodem_serial_net->space_ready);
        } else {
            EventBits_t bits = xEventGroupGetBits(_g_xmodem_serial_net->evt_group);
            bool http_done = (bits & EVT_HTTP_DONE) != 0;
            bool http_error = (bits & EVT_HTTP_ERROR) != 0;

            if (http_done || http_error) {
                break;
            }

            xSemaphoreTake(_g_xmodem_serial_net->data_ready,
                           pdMS_TO_TICKS(100));
        }
    }

    if (copied > 0) {
        _g_xmodem_serial_net->download_size += copied;
        if (_g_xmodem_serial_net->md5_initialized) {
            mbedtls_md5_update(&_g_xmodem_serial_net->md5_ctx, buffer, copied);
        }
    }

    if ((size_t)copied < buffer_size) {
        memset(buffer + copied, 0x1A, buffer_size - copied);
    }

    return buffer_size;
}

static int xmodem_serial_net_is_inbound_empty(void)
{
    return false;
}

static int xmodem_serial_net_is_outbound_full(void)
{
    return false;
}


static void xmodem_serial_net_cleanup(void)
{
    if (!_g_xmodem_serial_net) return;

    if (_g_xmodem_serial_net->xmodem) {
        xmodem_transmit_destory(_g_xmodem_serial_net->xmodem);
        _g_xmodem_serial_net->xmodem = NULL;
    }

    if (_g_xmodem_serial_net->md5_initialized) {
        mbedtls_md5_free(&_g_xmodem_serial_net->md5_ctx);
        _g_xmodem_serial_net->md5_initialized = false;
    }

    if (_g_xmodem_serial_net->url) {
        free(_g_xmodem_serial_net->url);
        _g_xmodem_serial_net->url = NULL;
    }
    if (_g_xmodem_serial_net->expected_md5) {
        free(_g_xmodem_serial_net->expected_md5);
        _g_xmodem_serial_net->expected_md5 = NULL;
    }
    if (_g_xmodem_serial_net->recv_buf) {
        heap_caps_free(_g_xmodem_serial_net->recv_buf);
        _g_xmodem_serial_net->recv_buf = NULL;
    }
    if (_g_xmodem_serial_net->buf_mutex) {
        vSemaphoreDelete(_g_xmodem_serial_net->buf_mutex);
        _g_xmodem_serial_net->buf_mutex = NULL;
    }
    if (_g_xmodem_serial_net->data_ready) {
        vSemaphoreDelete(_g_xmodem_serial_net->data_ready);
        _g_xmodem_serial_net->data_ready = NULL;
    }
    if (_g_xmodem_serial_net->space_ready) {
        vSemaphoreDelete(_g_xmodem_serial_net->space_ready);
        _g_xmodem_serial_net->space_ready = NULL;
    }
    if (_g_xmodem_serial_net->evt_group) {
        vEventGroupDelete(_g_xmodem_serial_net->evt_group);
        _g_xmodem_serial_net->evt_group = NULL;
    }

    heap_caps_free(_g_xmodem_serial_net);
    _g_xmodem_serial_net = NULL;
}

/* ---- HTTP 下载线程 ----
 * 调用 hal_http_download，数据通过 http_download_recv_cb 写入环形缓冲区 */
static void xmodem_serial_net_http_thread(void *p)
{
    int ret = -1;

    joyinside_log_info("HTTP download thread started");

    if (_g_xmodem_serial_net->url) {

        ret = hal_http_download(_g_xmodem_serial_net->url,
                                    _g_xmodem_serial_net->opt_port,
                                    -1, -1,
                                    http_download_recv_cb,
                                    NULL);
        int retry_cnt = 0;
        while ((ret != 0) && (_g_xmodem_serial_net->img_size > 0) 
                    && (_g_xmodem_serial_net->http_recv_size < _g_xmodem_serial_net->img_size)
                    && !_g_xmodem_serial_net->stop_flag) {
            ++ retry_cnt;
            if (retry_cnt >= XMODEM_HTTP_MAX_RETRY) {
                joyinside_log_err("ota retry_cnt(%d) max. fail", retry_cnt);
                break;
            }
            joyinside_log_err("ota failed, retry(%d) next 4000ms interval, http_recv=%d/%d",
                              retry_cnt, _g_xmodem_serial_net->http_recv_size,
                              _g_xmodem_serial_net->img_size);
            vTaskDelay(pdMS_TO_TICKS(4000));

            if (!_g_xmodem_serial_net || _g_xmodem_serial_net->stop_flag) {
                break;
            }
            ret = hal_http_download(_g_xmodem_serial_net->url,
                                    _g_xmodem_serial_net->opt_port,
                                    _g_xmodem_serial_net->http_recv_size,
                                    _g_xmodem_serial_net->img_size,
                                    http_download_recv_cb,
                                    NULL);
        }

        if (!_g_xmodem_serial_net) goto http_thread_exit;

        _g_xmodem_serial_net->http_ret = ret;

        if (ret == 0) {
            joyinside_log_info("HTTP download completed successfully");
            xEventGroupSetBits(_g_xmodem_serial_net->evt_group, EVT_HTTP_DONE);
        } else {
            joyinside_log_err("HTTP download failed, ret=%d", ret);
            _g_xmodem_serial_net->stop_flag = true;
            xEventGroupSetBits(_g_xmodem_serial_net->evt_group, EVT_HTTP_ERROR);
        }
    } else {
        joyinside_log_err("HTTP download url is NULL");
        _g_xmodem_serial_net->stop_flag = true;
        xEventGroupSetBits(_g_xmodem_serial_net->evt_group, EVT_HTTP_ERROR);
    }


    if (_g_xmodem_serial_net && _g_xmodem_serial_net->data_ready) {
        xSemaphoreGive(_g_xmodem_serial_net->data_ready);
    }

    if (_g_xmodem_serial_net) {
        _g_xmodem_serial_net->http_thread = NULL;
    }

http_thread_exit:
    vTaskDeleteWithCaps(NULL);
}

/* ---- xmodem 传输主线程 ----
 * 等待 HTTP 线程获取到 content_length 后创建 xmodem 传输器并持续传输 */
static void xmodem_serial_net_xmodem_thread(void *p)
{
    bool transmit_success = false;

    if (!_g_xmodem_serial_net || !_g_xmodem_serial_net->url) {
        joyinside_log_err("xmodem_serial_net not initialized");
        goto xmodem_exit;
    }

    if (_g_xmodem_serial_net->expected_md5) {
        mbedtls_md5_init(&_g_xmodem_serial_net->md5_ctx);
        if (mbedtls_md5_starts(&_g_xmodem_serial_net->md5_ctx) != 0) {
            joyinside_log_err("mbedtls_md5_starts failed");
            mbedtls_md5_free(&_g_xmodem_serial_net->md5_ctx);
        } else {
            _g_xmodem_serial_net->md5_initialized = true;
        }
    }

    int wait_count = 0;
    while (_g_xmodem_serial_net->img_size == 0 && !_g_xmodem_serial_net->stop_flag) {
        EventBits_t bits = xEventGroupGetBits(_g_xmodem_serial_net->evt_group);
        if (bits & EVT_HTTP_ERROR) {
            joyinside_log_err("HTTP error before getting content_length");
            goto xmodem_exit;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
        if (++wait_count > 3000) { /* 30s 超时 */
            joyinside_log_err("Timeout waiting for content_length");
            goto xmodem_exit;
        }
    }

    if (_g_xmodem_serial_net->stop_flag) goto xmodem_exit;

    int content_len = _g_xmodem_serial_net->img_size;
    joyinside_log_info("img_size = %d, creating xmodem transmitter", content_len);

    size_t mod_num = content_len % XMODEM_BLOCK_SIZE;
    if (mod_num == 0) {
        _g_xmodem_serial_net->padded_size = content_len;
    } else {
        _g_xmodem_serial_net->padded_size = content_len + XMODEM_BLOCK_SIZE - mod_num;
    }

    _g_xmodem_serial_net->xmodem = xmodem_transmit_create(XMODEM_TYPE_1K,
                                                          _g_xmodem_serial_net->padded_size);
    if (!_g_xmodem_serial_net->xmodem) {
        joyinside_log_err("create xmodem transmitter failed");
        goto xmodem_exit;
    }

    xmodem_transmitter_set_callback_write(_g_xmodem_serial_net->xmodem, xmodem_uart_write);
    xmodem_transmitter_set_callback_read(_g_xmodem_serial_net->xmodem, xmodem_uart_read);
    xmodem_transmitter_set_callback_get_buffer(_g_xmodem_serial_net->xmodem, xmodem_serial_net_get_data);
    xmodem_transmitter_set_callback_is_inbound_empty(_g_xmodem_serial_net->xmodem, xmodem_serial_net_is_inbound_empty);
    xmodem_transmitter_set_callback_is_outbound_full(_g_xmodem_serial_net->xmodem, xmodem_serial_net_is_outbound_full);

    
    while (!_g_xmodem_serial_net->stop_flag) {
        xmodem_transmit_process(_g_xmodem_serial_net->xmodem, xTaskGetTickCount() * portTICK_PERIOD_MS);
        xmodem_transmit_status_t st = xmodem_transmit_state(_g_xmodem_serial_net->xmodem);
        if (st == XMODEM_TRANSMIT_COMPLETE) {
            joyinside_log_info("xmodem transmit complete, total=%d", _g_xmodem_serial_net->download_size);
            xmodem_verify_md5_checksum();
            transmit_success = true;
            break;
        } else if (st == XMODEM_TRANSMIT_ABOUT_TRANSFER) {
            joyinside_log_err("xmodem transmit aborted");
            cloud_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_WRITE_FLASH_FAILED, 0);
            break;
        }

        if (st == XMODEM_TRANSMIT_WAIT_FOR_C_ACK ||
            st == XMODEM_TRANSMIT_WAIT_FOR_C ||
            st == XMODEM_TRANSMIT_WAIT_FOR_EOT_ACK ||
            st == XMODEM_TRANSMIT_WAIT_FOR_ETB_ACK) {
            if (_g_xmodem_serial_net->img_size > 0) {
                int percent = _g_xmodem_serial_net->download_size * 100 /_g_xmodem_serial_net->img_size;
                if (percent - _g_xmodem_serial_net->last_report_percent >= 5) {
                    _g_xmodem_serial_net->last_report_percent = percent;
                    if (percent >= 100) _g_xmodem_serial_net->last_report_percent = 99;
                    cloud_ota_state_report(NULL, OTA_STATE_IN_PROGRESS, 0, percent);
                }
            }
            taskYIELD();
        } else {
            taskYIELD();
        }
    }

xmodem_exit:
    /* 停止 HTTP 线程 */
    _g_xmodem_serial_net->stop_flag = true;
    if (_g_xmodem_serial_net->space_ready) {
        xSemaphoreGive(_g_xmodem_serial_net->space_ready);
    }

    int exit_wait= 0;
    while (_g_xmodem_serial_net->http_thread != NULL && exit_wait < 500) {
        vTaskDelay(pdMS_TO_TICKS(10));
        exit_wait++;
    }

    xmodem_serial_net_cleanup();

    uart_exit_xmodem_net_mode();
    if (transmit_success) {
        cloud_ota_state_report(NULL, OTA_STATE_SUCCESS, 0, 100);
    } else {
        cloud_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_WRITE_FLASH_FAILED, 0);
    }
    vTaskDelay(pdMS_TO_TICKS(10000));
    reset_req_notify_all_timeout(10);

    vTaskDeleteWithCaps(NULL);
}

int xmodem_serial_net_start(const char *url, char *md5, void *usr_data)
{
    if (_g_xmodem_serial_net) {
        joyinside_log_warn("xmodem_serial_net already started");
        return -1;
    }
    if (url == NULL) {
        joyinside_log_err("url is NULL");
        return -1;
    }

    _g_xmodem_serial_net = (xmodem_serial_net_t *)heap_caps_malloc(sizeof(xmodem_serial_net_t),
                                                                   MALLOC_CAP_SPIRAM);
    if (!_g_xmodem_serial_net) {
        joyinside_log_err("OOM at alloc xmodem_serial_net");
        return -1;
    }
    memset(_g_xmodem_serial_net, 0, sizeof(xmodem_serial_net_t));

    _g_xmodem_serial_net->url = strdup(url);
    if (!_g_xmodem_serial_net->url) {
        joyinside_log_err("OOM at strdup url");
        heap_caps_free(_g_xmodem_serial_net);
        _g_xmodem_serial_net = NULL;
        return -1;
    }

    if (md5 && strlen(md5) == 32) {
        _g_xmodem_serial_net->expected_md5 = strdup(md5);
    } else {
        _g_xmodem_serial_net->expected_md5 = NULL;
        if (md5) {
            joyinside_log_warn("Invalid MD5 format, skipping verification");
        }
    }

    _g_xmodem_serial_net->usr_data    = usr_data;
    _g_xmodem_serial_net->stop_flag   = false;
    _g_xmodem_serial_net->md5_initialized = false;

    _g_xmodem_serial_net->recv_buf_size = XMODEM_BUF_DEFAULT_SIZE;
    _g_xmodem_serial_net->recv_buf = (uint8_t *)heap_caps_malloc(_g_xmodem_serial_net->recv_buf_size,
                                                                 MALLOC_CAP_SPIRAM);
    if (!_g_xmodem_serial_net->recv_buf) {
        joyinside_log_err("OOM at alloc recv_buf %d", _g_xmodem_serial_net->recv_buf_size);
        xmodem_serial_net_cleanup();
        return -1;
    }
    _g_xmodem_serial_net->recv_buf_write_pos = 0;
    _g_xmodem_serial_net->recv_buf_read_pos = 0;

    _g_xmodem_serial_net->buf_mutex = xSemaphoreCreateMutex();
    _g_xmodem_serial_net->data_ready = xSemaphoreCreateBinary();
    _g_xmodem_serial_net->space_ready = xSemaphoreCreateBinary();
    _g_xmodem_serial_net->evt_group = xEventGroupCreate();

    if (!_g_xmodem_serial_net->buf_mutex || !_g_xmodem_serial_net->data_ready ||
        !_g_xmodem_serial_net->space_ready || !_g_xmodem_serial_net->evt_group) {
        joyinside_log_err("Failed to create sync primitives");
        xmodem_serial_net_cleanup();
        return -1;
    }

    xSemaphoreGive(_g_xmodem_serial_net->space_ready);

    TaskHandle_t http_handle = NULL;
    BaseType_t xret = xTaskCreatePinnedToCoreWithCaps(xmodem_serial_net_http_thread, "xmodem_http",
                                                     6 * 1024, NULL, 4, &http_handle,
                                                     tskNO_AFFINITY, MALLOC_CAP_SPIRAM);
    if (xret != pdPASS || http_handle == NULL) {
        joyinside_log_err("create xmodem_http task failed");
        xmodem_serial_net_cleanup();
        return -1;
    }
    _g_xmodem_serial_net->http_thread = http_handle;


    TaskHandle_t xmodem_handle = NULL;
    xret = xTaskCreatePinnedToCoreWithCaps(xmodem_serial_net_xmodem_thread, "xmodem_tx",
                                           8 * 1024, NULL, 1, &xmodem_handle,
                                           tskNO_AFFINITY, MALLOC_CAP_SPIRAM);
    if (xret != pdPASS || xmodem_handle == NULL) {
        joyinside_log_err("create xmodem_tx task failed");
        _g_xmodem_serial_net->stop_flag = true;
        xSemaphoreGive(_g_xmodem_serial_net->space_ready);
        return -1;
    }
    _g_xmodem_serial_net->xmodem_thread = xmodem_handle;

    return 0;
}

int xmodem_serial_net_stop(void)
{
    if (!_g_xmodem_serial_net) {
        return -1;
    }
    _g_xmodem_serial_net->stop_flag = true;


    if (_g_xmodem_serial_net->space_ready) {
        xSemaphoreGive(_g_xmodem_serial_net->space_ready);
    }
    if (_g_xmodem_serial_net->data_ready) {
        xSemaphoreGive(_g_xmodem_serial_net->data_ready);
    }

    return 0;
}

void xmodem_fireware_download_cb(int result, void *user_data)
{
    xiot_ota_param_t *param = (xiot_ota_param_t *)user_data;
    if (!param) {
        joyinside_log_err("xmodem_fireware_download_cb: param is NULL");
        return;
    }

    if (result != 0) {
        joyinside_log_err("firmware download failed, version=%s", param->version);
        cloud_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_DOWNLOAD_FAILED, 0);
        ota_active_type_set(OTA_TYPE_NONE);
        free(param);
        return;
    }

    if (joyinside_calculate_file_crc32(param->fireware_path, param->fireware_size, &param->crc32) != 0) {
        joyinside_log_err("calculate crc32 fail, path=%s", param->fireware_path);
        cloud_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_VERFICATION_FAILED, 0);
        ota_active_type_set(OTA_TYPE_NONE);
        free(param);
        return;
    }

    joyinside_log_info("download done, start ota: version=%s, md5=%s, crc32=0x%x", param->version, param->md5, param->crc32);
    xmodem_ota_start_at_protocol(param);
}