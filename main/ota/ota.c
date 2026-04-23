#include <assert.h>
#include <string.h>
#include "cloud.h"
#include "hal_http.h"
#include "os_hal.h"
#include "hal_log.h"
#include "esp_ota_ops.h"
#include "ota.h"
#include "esp_system.h"
#include "esp_mac.h"
#include "mbedtls/md5.h"  // MD5计算支持

static void *_ota_thread;
static char *_url;
static int _img_size;
static int _download_size;
static int _percent;
static int _err;
static ota_cb_t _ota_cb;
static void *_usr_data;
static char *_expected_md5;           // 期望的MD5值
static mbedtls_md5_context _md5_ctx;  // MD5计算上下文
static bool _md5_initialized;        // MD5上下文初始化标志

static int ota_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    esp_ota_handle_t handle = (esp_ota_handle_t)param;
    
    if (!_img_size) {
        _img_size = content_length;
        _download_size = 0;
        _percent = 0;
        
        // 初始化MD5计算上下文
        if (_expected_md5 && strlen(_expected_md5) == 32) {
            mbedtls_md5_init(&_md5_ctx);
            mbedtls_md5_starts(&_md5_ctx);
            _md5_initialized = true;
        }
    }
    
    // 写入OTA分区
    esp_err_t err = esp_ota_write(handle, buf, len);
    if (err != ESP_OK) {
        hal_log_err("esp_ota_write offset(%d) len(%d) fail", offset, len);
        _err = 1;
        return -1;
    }
    
    // 更新MD5计算
    if (_md5_initialized) {
        mbedtls_md5_update(&_md5_ctx, buf, len);
    }
    
    // 更新下载进度
    _download_size += len;
    int percent = _download_size * 100 / _img_size;
    if (percent - _percent >= 5) {
        _percent = percent;
        if (_percent >= 100)
            _percent = 99;
        _ota_cb(_usr_data, OTA_STATE_IN_PROGRESS, 0, _percent);
    }
    
    return 0;
}

static int verify_md5_checksum(void)
{
    if (!_md5_initialized || !_expected_md5) {
        hal_log_info("MD5 verification skipped (no expected MD5)");
        return 0; // 跳过校验
    }
    
    unsigned char calculated_md5[16];
    char calculated_md5_str[33] = {0};
    
    // 完成MD5计算
    mbedtls_md5_finish(&_md5_ctx, calculated_md5);
    mbedtls_md5_free(&_md5_ctx);
    
    // 转换为十六进制字符串
    for (int i = 0; i < 16; i++) {
        sprintf(calculated_md5_str + (i * 2), "%02x", calculated_md5[i]);
    }
    
    hal_log_info("Expected MD5: %s", _expected_md5);
    hal_log_info("Calculated MD5: %s", calculated_md5_str);
    
    // 比较MD5值
    if (strcasecmp(_expected_md5, calculated_md5_str) == 0) {
        hal_log_info("MD5 verification passed");
        return 0;
    } else {
        hal_log_err("MD5 verification failed");
        return -1;
    }
}

#include "esp_heap_caps.h"
#include "nimble_app.h"
static void ota_thread(void *p)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    assert(part != NULL);

    nimble_app_stop();
    hal_log_info("ota start, heap_caps_get_free_size(MALLOC_CAP_8BIT) = %d", heap_caps_get_free_size(MALLOC_CAP_8BIT));

    int result = 0, ret = 0;
    esp_ota_handle_t handle;
    esp_err_t err = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    assert(err == ESP_OK);

    if (_url) {
        ret = hal_http_download(_url, 0, -1, -1, ota_recv_cb, (void *)handle);

        int retry_cnt = 0;
        while (!_err && (ret != 0) && (_img_size > 0) && (_download_size < _img_size)) {
            ++ retry_cnt;
            if (retry_cnt >= 4) {
                hal_log_err("ota retry_cnt(%d) max, fail", retry_cnt);
                break;
            }

            hal_log_err("ota fail, retry(%d) next 4000 ms interval", retry_cnt);
            hal_thread_sleep(4000);
            ret = hal_http_download(_url, 0, _download_size, _img_size, ota_recv_cb, (void *)handle);
        }

        if ((ret != 0) || (_err != 0)) {
            // 清理MD5上下文
            if (_md5_initialized) {
                mbedtls_md5_free(&_md5_ctx);
                _md5_initialized = false;
            }
            esp_ota_abort(handle);
            result = OTA_STATE_RESULT_DOWNLOAD_FAILED;
        } else {
            // 进行MD5校验
            int md5_ret = verify_md5_checksum();
            if (md5_ret != 0) {
                hal_log_err("MD5 verification failed, aborting OTA");
                esp_ota_abort(handle);
                ret = -1;
                result = OTA_STATE_RESULT_VERFICATION_FAILED;
            } else {
                err = esp_ota_end(handle);
                if (err != ESP_OK) {
                    hal_log_err("esp_ota_end err(%d)", err);
                    ret = -1;
                    result = OTA_STATE_RESULT_VERFICATION_FAILED;
                } else {
                    err = esp_ota_set_boot_partition(part);
                    if (err != ESP_OK) {
                        ret = -1;
                        result = OTA_STATE_RESULT_WRITE_FLASH_FAILED;
                        hal_log_err("esp_ota_set_boot_partition fail, ret(%d)", err);
                    } else {
                        hal_log_info("esp_ota success");
                    }
                }
            }
        }
    } else {
        ret = -1;
        result = OTA_STATE_RESULT_VERSOIN_VERFICATION_FAILED;
    }

    if (ret == 0) {
        _ota_cb(_usr_data, OTA_STATE_SUCCESS, 0, 100);
        cloud_disconnect();
        hal_log_info("ota success, wait system restart after 3 seconds");
        hal_thread_sleep(3000);
        esp_restart();
    } else {
        hal_log_err("ota fail, end exit");
        _ota_cb(_usr_data, OTA_STATE_FAIL, result, _percent);
        cloud_disconnect();
        nimble_app_restart();
        hal_thread_sleep(3000);
        esp_restart();
    }

    if (_expected_md5) {
        free(_expected_md5);
        _expected_md5 = NULL;
    }

    if (_md5_initialized) {
        mbedtls_md5_free(&_md5_ctx);
        _md5_initialized = false;
    }

    free(_url);
    _url = NULL;
    _ota_thread = NULL;
    hal_thread_delete(NULL);
}

void ota_start(const char *url, ota_cb_t cb, char *md5, void *usr_data)
{
    if (_ota_thread)
        return;

    assert(_url == NULL);
    _url = strdup(url);

    // 保存期望的MD5值
    if (md5 && strlen(md5) == 32) {
        _expected_md5 = strdup(md5);
    } else {
        _expected_md5 = NULL;
        if (md5) {
            hal_log_warn("Invalid MD5 format, skipping verification");
        }
    }

    _err = 0;
    _img_size = 0;
    _download_size = 0;
    _md5_initialized = false;
    _ota_cb = cb;
    _usr_data = usr_data;
    _ota_thread = hal_thread_create("ota", ota_thread, NULL, 4096, 4);
}
