#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/uart.h"

#include "hal_log.h"
#include "hal_err.h"
#include "joyinside_common.h"
#include "protocol.h"
#include "uart_handler.h"
#include "dev_info.h"

#include "object_model.h"

#include "xmodem.h"
#include "xmodem_transmitter.h"
#include "xmodem_ota.h"
#include "ota.h"
#include "cloud.h"



typedef struct {
    TaskHandle_t xmodem_thread;

    int img_size;        /* 实际固件大小（HTTP Content-Length） */
    int padded_size;     /* 按 XMODEM_BLOCK_SIZE 对齐后的大小 */
    int download_size;   /* 已通过 get_data 输出给 xmodem 的字节数 */
    int last_report_percent;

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

/* ---- xmodem 文件传输线程 ----
 * 从本地文件读取固件并通过 xmodem 传输，含进度上报 */
static void xmodem_file_transmit_thread(void *p)
{
    (void)p;
    bool transmit_success = false;

    if (!_g_xmodem || !_g_xmodem->xmodem) {
        hal_log_err("xmodem_file_transmit_thread: not initialized");
        goto file_xmodem_exit;
    }

    size_t total_size = _g_xmodem->ota_file_size;
    int last_report_percent = 0;

    while (1) {
        xmodem_transmit_process(_g_xmodem->xmodem, xTaskGetTickCount() * portTICK_PERIOD_MS);
        xmodem_transmit_status_t st = xmodem_transmit_state(_g_xmodem->xmodem);

        if (st == XMODEM_TRANSMIT_COMPLETE) {
            hal_log_info("xmodem file transmit complete");
            transmit_success = true;
            break;
        } else if (st == XMODEM_TRANSMIT_ABOUT_TRANSFER) {
            hal_log_err("xmodem file transmit aborted");
            break;
        }

        if (st == XMODEM_TRANSMIT_WAIT_FOR_C_ACK ||
            st == XMODEM_TRANSMIT_WAIT_FOR_C ||
            st == XMODEM_TRANSMIT_WAIT_FOR_EOT_ACK ||
            st == XMODEM_TRANSMIT_WAIT_FOR_ETB_ACK) {
            if (total_size > 0) {
                int fd_pos = (int)lseek(_g_xmodem->ota_file_fd, 0, SEEK_CUR);
                if (fd_pos > 0) {
                    int percent = fd_pos * 100 / (int)total_size;
                    if (percent > 99) percent = 99;
                    if (percent - last_report_percent >= 5) {
                        last_report_percent = percent;
                        cloud_ota_state_report(NULL, OTA_STATE_IN_PROGRESS, 0, percent);
                    }
                }
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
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

    vTaskDelete(NULL);
}

void *xmodem_start(char *fireware_path, size_t fireware_size)
{
    if (_g_xmodem) {
        hal_log_warn("xmodem has been actived");
        return _g_xmodem->xmodem;
    }
    _g_xmodem = (xmodem_ota_t *)malloc(sizeof(xmodem_ota_t));
    if (!_g_xmodem) {
        hal_log_err("OOM at malloc xmodem");
        return NULL;
    }
    memset(_g_xmodem, 0, sizeof(xmodem_ota_t));

    _g_xmodem->ota_file_fd = open(fireware_path, O_RDONLY);
    if (_g_xmodem->ota_file_fd < 0) {
        hal_log_err("open file %s failed", fireware_path);
        goto xmodem_start_failed;
    }
    size_t mod_num = fireware_size % XMODEM_BLOCK_SIZE;
    uint32_t xmodem_firmware_size = 0;
    if (mod_num == 0) {
        xmodem_firmware_size = fireware_size;
    } else {
        xmodem_firmware_size = fireware_size + XMODEM_BLOCK_SIZE - mod_num;
    }

    _g_xmodem->xmodem = xmodem_transmit_create(XMODEM_TYPE_128, fireware_size);
    if (!_g_xmodem->xmodem) {
        hal_log_err("create xmodem transmitter failed");
        goto xmodem_start_failed;
    }

    xmodem_transmitter_set_callback_write(_g_xmodem->xmodem, xmodem_uart_write);
    xmodem_transmitter_set_callback_read(_g_xmodem->xmodem, xmodem_uart_read);
    xmodem_transmitter_set_callback_get_buffer(_g_xmodem->xmodem, xmodem_get_fireware_data);
    xmodem_transmitter_set_callback_is_inbound_empty(_g_xmodem->xmodem, xmodem_is_inbound_empty);
    xmodem_transmitter_set_callback_is_outbound_full(_g_xmodem->xmodem, xmdoem_is_outbound_full);

    TaskHandle_t xmodem_handle = NULL;
    BaseType_t xret = xTaskCreate(xmodem_file_transmit_thread, "xmodem_transmitter_task", 4096, NULL, 5, &xmodem_handle);
    if (xret != pdPASS || xmodem_handle == NULL) {
        hal_log_err("create xmodem_file_tx task failed");
        goto xmodem_start_failed;
    }
    _g_xmodem->xmodem_thread = xmodem_handle;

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
        hal_log_err("_g_xmodem is NULL");
        return HAL_ERR_INVALID_ARG;
    }

    // close fd
    int ret = close(_g_xmodem->ota_file_fd);
    if (ret < 0) {
        hal_log_err("close file failed");
        return HAL_ERR_FAIL;
    }
    _g_xmodem->ota_file_fd = -1;

    if (_g_xmodem->xmodem) {
        xmodem_transmit_destory(_g_xmodem->xmodem);
    }

    free(_g_xmodem);
    _g_xmodem = NULL;
    
    return HAL_ERR_OK;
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
        hal_log_err("lseek failed, errno=%d (%s)", errno, strerror(errno));
        return 0;
    }

    ssize_t ret = read(_g_xmodem->ota_file_fd, buffer, buffer_size);
    if (ret < 0) {
        hal_log_err("read failed, errno=%d (%s)", errno, strerror(errno));
        return 0;
    }

    if ((size_t)ret < buffer_size) {
        memset(buffer + ret, 0xFF, buffer_size - ret);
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
        hal_log_err("user_data is NULL");
        return;
    }
    // xiot_ota_param_t *param = (xiot_ota_param_t *)user_data;
    uint8_t result = data[0];
    if (result == 0) {
        hal_log_info("start ota success");
        // int ret = uart_enter_xmodem_mode(param->fireware_path, param->fireware_size);
        // if (ret != HAL_ERR_OK) {
        //     hal_log_err("enter xmodem mode failed");
        //     // 重试处理
        // }
    } else {
        hal_log_info("protocol_write_ota_start_rsp: ota busy");
    }

    free(user_data);
}

#define PROTOCOL_PROP_OTA_START_RSP_TIMEOUT_MS      (400)
int xmodem_ota_start_at_protocol(void *user_data)
{
    if (user_data == NULL) {
        hal_log_err("user_data is NULL");
        return HAL_ERR_INVALID_ARG;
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
    return HAL_ERR_OK;
}


int xiot_check_ota_message(xiot_props_t *p, xiot_ota_param_t *param)
{
    for (int i = 0; i < p->prop_cnt; i++) {
        if (p->infos[i].piid == XIOT_PIID_UPDATE_FIRM) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                hal_log_err("piid(%d)->firm_ver val_type(%d) not string", XIOT_PIID_UPDATE_FIRM, p->vals[i].type);
                return -1;
            }
            strncpy(param->version, p->vals[i].s, sizeof(param->version) - 1);
            param->version[XMODEM_OTA_VERSION_MAX_LEN] = '\0';
        } else if (p->infos[i].piid == XIOT_PIID_MD5) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                hal_log_err("piid(%d)->md5 val_type(%d) not string", XIOT_PIID_MD5, p->vals[i].type);
            }
            strncpy(param->md5, p->vals[i].s, sizeof(param->md5) - 1);
            param->md5[XMODEM_OTA_MD5_MAX_LEN] = '\0';
        } else if (p->infos[i].piid == XIOT_PIID_URL) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                hal_log_err("piid(%d)->firm_url val_type(%d) not string", XIOT_PIID_URL, p->vals[i].type);
                return -1;
            }
            strncpy(param->url, p->vals[i].s, sizeof(param->url) - 1);
            param->url[XMODEM_OTA_URL_MAX_LEN] = '\0';
        } else if (p->infos[i].piid == XIOT_PIID_FIRMWARE_TYPE) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                hal_log_err("piid(%d)->type val_type(%d) not string", XIOT_PIID_FIRMWARE_TYPE, p->vals[i].type);
                return -1;
            }
            strncpy(param->type, p->vals[i].s, sizeof(param->type) - 1);
            param->type[XMODEM_OTA_TYPE_MAX_LEN] = '\0';
        } else if (p->infos[i].piid == XIOT_PIID_FILE_SIZE) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_INT32) {
                hal_log_err("piid(%d)->size val_type(%d) not int32", XIOT_PIID_FILE_SIZE, p->vals[i].type);
                return -1;
            }
            param->fireware_size = p->vals[i].i;
        } else if (p->infos[i].piid == XIOT_PIID_SHA256) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                hal_log_err("piid(%d)->sha256 val_type(%d) not string", XIOT_PIID_SHA256, p->vals[i].type);
                return -1;
            }
            strncpy(param->sha256, p->vals[i].s, sizeof(param->sha256) - 1);
            param->sha256[XMODEM_OTA_SHA256_MAX_LEN] = '\0';
        }
    }
    return 0;
}

void xmodem_fireware_download_cb(int result, void *user_data)
{
    xiot_ota_param_t *param = (xiot_ota_param_t *)user_data;
    if (!param) {
        hal_log_err("xmodem_fireware_download_cb: param is NULL");
        return;
    }

    if (result != 0) {
        hal_log_err("firmware download failed, version=%s", param->version);
        cloud_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_DOWNLOAD_FAILED, 0);
        free(param);
        return;
    }

    if (joyinside_calculate_file_crc32(param->fireware_path, param->fireware_size, &param->crc32) != 0) {
        hal_log_err("calculate crc32 fail, path=%s", param->fireware_path);
        cloud_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_VERFICATION_FAILED, 0);
        free(param);
        return;
    }

    hal_log_info("download done, start ota: version=%s, md5=%s, crc32=0x%x", param->version, param->md5, param->crc32);
    xmodem_ota_start_at_protocol(param);
}