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
#include "joyinside_common.h"
#include "protocol.h"
#include "uart_handler.h"
#include "dev_info.h"

#include "object_model.h"

#include "xmodem.h"
#include "xmodem_transmitter.h"
#include "xmodem_ota.h"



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

bool xmodem_ota_is_running(void)
{
    return _g_xmodem != NULL;
}

void *xmodem_start(char *fireware_path, size_t fireware_size)
{
    if (_g_xmodem) {
        joyinside_log_warn("xmodem has been actived");
        return _g_xmodem->xmodem;
    }
    _g_xmodem = (xmodem_ota_t *)malloc(sizeof(xmodem_ota_t));
    if (!_g_xmodem) {
        joyinside_log_err("OOM at malloc xmodem");
        return NULL;
    }
    memset(_g_xmodem, 0, sizeof(xmodem_ota_t));

    _g_xmodem->ota_file_fd = open(fireware_path, O_RDONLY);
    if (_g_xmodem->ota_file_fd < 0) {
        joyinside_log_err("open file %s failed", fireware_path);
        goto xmodem_start_failed;
    }
    /* 向上取整到整块; mod==0(恰好整块)时不能再加一整块,否则会多发一包全 0x1A。 */
    _g_xmodem->ota_file_size =
        ((fireware_size + XMODEM_BLOCK_SIZE - 1) / XMODEM_BLOCK_SIZE) * XMODEM_BLOCK_SIZE;

    _g_xmodem->xmodem = xmodem_transmit_create(_g_xmodem->ota_file_size);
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

    if (!uart_protocol_send(PROTOCOL_CMD_WRITE_OTA_START,
                            PROTOCOL_CMD_WRITE_OTA_START_RSP,
                            payload,
                            offset,
                            PROTOCOL_PROP_OTA_START_RSP_TIMEOUT_MS,
                            protocol_write_ota_start_rsp,
                            user_data)) {
        /* Not enqueued -> the ack callback never runs, so the caller keeps
           ownership of user_data and must free it. */
        joyinside_log_err("WRITE_OTA_START enqueue failed");
        return JOYINSIDE_ERR_FAIL;
    }
    return JOYINSIDE_ERR_OK;
}


int xiot_check_ota_message(xiot_props_t *p, xiot_ota_param_t *param)
{
    for (int i = 0; i < p->prop_cnt; i++) {
        if (p->infos[i].piid == AC_PIID_UPDATE_FIRM) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                joyinside_log_err("piid(%d)->firm_ver val_type(%d) not string", AC_PIID_UPDATE_FIRM, p->vals[i].type);
                return -1;
            }
            strncpy(param->version, p->vals[i].s, sizeof(param->version) - 1);
            param->version[XMODEM_OTA_VERSION_MAX_LEN] = '\0';
        } else if (p->infos[i].piid == AC_PIID_MD5) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                joyinside_log_err("piid(%d)->md5 val_type(%d) not string", AC_PIID_MD5, p->vals[i].type);
            }
            strncpy(param->md5, p->vals[i].s, sizeof(param->md5) - 1);
            param->md5[XMODEM_OTA_MD5_MAX_LEN] = '\0';
        } else if (p->infos[i].piid == AC_PIID_URL) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                joyinside_log_err("piid(%d)->firm_url val_type(%d) not string", AC_PIID_URL, p->vals[i].type);
                return -1;
            }
            strncpy(param->url, p->vals[i].s, sizeof(param->url) - 1);
            param->url[XMODEM_OTA_URL_MAX_LEN] = '\0';
        } else if (p->infos[i].piid == AC_PIID_FIRMWARE_TYPE) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                joyinside_log_err("piid(%d)->type val_type(%d) not string", AC_PIID_FIRMWARE_TYPE, p->vals[i].type);
                return -1;
            }
            strncpy(param->type, p->vals[i].s, sizeof(param->type) - 1);
            param->type[XMODEM_OTA_TYPE_MAX_LEN] = '\0';
        } else if (p->infos[i].piid == AC_PIID_FILE_SIZE) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_INT32) {
                joyinside_log_err("piid(%d)->size val_type(%d) not int32", AC_PIID_FILE_SIZE, p->vals[i].type);
                return -1;
            }
            param->fireware_size = p->vals[i].i;
        } else if (p->infos[i].piid == AC_PIID_SHA256) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                joyinside_log_err("piid(%d)->sha256 val_type(%d) not string", AC_PIID_SHA256, p->vals[i].type);
                return -1;
            }
            strncpy(param->sha256, p->vals[i].s, sizeof(param->sha256) - 1);
            param->sha256[XMODEM_OTA_SHA256_MAX_LEN] = '\0';
        }
    }
    return 0;
}