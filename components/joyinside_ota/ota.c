#include <assert.h>
#include <string.h>
#include "cloud.h"
#include "joyinside_http.h"
#include "os_hal.h"
#include "joyinside_log.h"
#include "esp_ota_ops.h"
#include "ota.h"
#include "esp_system.h"
#include "esp_mac.h"

static void *_ota_thread;
static char *_url;
static int _img_size;
static int _download_size;
static int _percent;
static int _err;
static ota_cb_t _ota_cb;
static void *_usr_data;

static int ota_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    esp_ota_handle_t handle = (esp_ota_handle_t )param;
    if (!_img_size) {
        _img_size = content_length;
        _download_size = 0;
        _percent = 0;
    }
    esp_err_t err = esp_ota_write(handle, buf, len);
    if (err != ESP_OK) {
        joyinside_log_err("esp_ota_write offset(%d) len(%d) fail", offset, len);
        _err = 1;
        return -1;
    } else {
        _download_size += len;
        int perecnt = _download_size * 100 / _img_size;
        if (perecnt - _percent >= 5) {
            _percent = perecnt;
            if (_percent >= 100)
                _percent = 99;
            _ota_cb(_usr_data, OTA_STATE_IN_PROGRESS, _percent);
        }
    }

    return 0;
}
#include "esp_heap_caps.h"
#include "nimble_app.h"

static void ota_thread(void *p)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    assert(part != NULL);

    //nimble_app_stop();
    joyinside_log_info("ota start, heap_caps_get_free_size(MALLOC_CAP_8BIT) = %d", heap_caps_get_free_size(MALLOC_CAP_8BIT));

    esp_ota_handle_t handle;
    esp_err_t err = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    assert(err == ESP_OK);

    int ret = joyinside_http_download(_url, 0, -1, -1, ota_recv_cb, (void *)handle);

    int retry_cnt = 0;
    while (!_err && (ret != 0) && (_img_size > 0) && (_download_size < _img_size)) {
        ++ retry_cnt;
        if (retry_cnt >= 4) {
            joyinside_log_err("ota retry_cnt(%d) max, fail", retry_cnt);
            break;
        }

        joyinside_log_err("ota fail, retry(%d) next 4000 ms interval", retry_cnt);
        hal_thread_sleep(4000);
        ret = joyinside_http_download(_url, 0, _download_size, _img_size, ota_recv_cb, (void *)handle);
    }

    if ((ret != 0) || (_err != 0)) {
        esp_ota_abort(handle);
    } else {
        err = esp_ota_end(handle);
        if (err != ESP_OK) {
            joyinside_log_err("esp_ota_end err(%d)", err);
            ret = -1;
        } else {
            err = esp_ota_set_boot_partition(part);
            if (err != ESP_OK) {
                ret = -1;
                joyinside_log_err("esp_ota_set_boot_partition fail, ret(%d)", err);
            } else {
                joyinside_log_info("esp_ota success");
            }
        }
    }

    if (ret == 0) {
        _ota_cb(_usr_data, OTA_STATE_SUCCESS, 100);
        joyinside_log_info("ota success, wait system restart after 3 seconds");
        hal_thread_sleep(3000);
        esp_restart();
    } else {
        joyinside_log_err("ota fail, end exit");
        _ota_cb(_usr_data, OTA_STATE_FAIL, _percent);
    }

    free(_url);
    _url = NULL;
    _ota_thread = NULL;
    hal_thread_delete(NULL);
}

void ota_start(const char *url, ota_cb_t cb, void *usr_data)
{
    if (_ota_thread)
        return;

    assert(_url == NULL);
    _url = strdup(url);
    _err = 0;
    _img_size = 0;
    _download_size = 0;
    _ota_cb = cb;
    _usr_data = usr_data;
    //_ota_thread = hal_thread_create("ota", ota_thread, NULL, 4096, 4);
    _ota_thread = xTaskCreate(ota_thread, "ota", 4096, NULL, 4, &handle);
}

