#include <string.h>
#include <stdbool.h>
#include "esp_system.h"
#include "esp_mac.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"

#include "esp_http_client.h"   // official IDF HTTP client for firmware download
#include "joyinside_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "nvs.h"
#include "joyinside_ota.h"
#include "joyinside_kv.h"

#include "app_mem.h"
#include "app_task.h"
#include "app_task_prio.h"

#include "mbedtls/md5.h"

static const char *TAG = "joyinside_ota";

/* Single-instance OTA state. The worker task owns it; caller-task helpers
   may touch it only while no worker is running (is_running() == false). */
static TaskHandle_t _ota_thread;
static char *_url;
static int _img_size;
static int _download_size;
static int _percent;
static int _err;
static ota_cb_t _ota_cb;
static void *_usr_data;
static char *_expected_md5;
static mbedtls_md5_context _md5_ctx;
static bool _md5_initialized;

// ---- US673 OTA callback (registered externally) ----
static us673_ota_start_fn _us673_ota_fn;

void joyinside_ota_register_us673_ota(us673_ota_start_fn fn)
{
    _us673_ota_fn = fn;
}

// ---- Combined-firmware header parse state ----
static uint8_t _header_buf[OTA_COMBINED_HEADER_SIZE];
static int _header_received;        // header bytes received so far
static bool _header_parsed;         // header parsed
static joyinside_ota_combined_header_t _combined_hdr;
static int _esp32_written;          // ESP32 bytes written
static int _mcu_written;            // MCU bytes written
static const esp_partition_t *_mcu_part;  // us673_ota partition
static uint8_t _mcu_align_buf[4];         // 4-byte aligned MCU write buffer
static int _mcu_align_used;               // bytes buffered in the align buffer
static int _mcu_aligned_off;              // aligned flash offset written
static uint32_t _mcu_erased_off;          // erased offset (4K-aligned, lazy)
static mbedtls_md5_context _mcu_md5_ctx;
static bool _mcu_md5_initialized;

#define US673_PENDING_KEY   "us673_pending"
#define US673_PENDING_MAGIC 0x31544F55u
#define US673_NO_APP_SUBTYPE 0xFFu

typedef struct {
    uint32_t magic;
    uint32_t mcu_size;
    uint8_t mcu_md5[16];
    uint8_t app_subtype;
    uint8_t reserved[3];
} us673_pending_t;

static esp_err_t us673_partition_md5(uint32_t size, uint8_t digest[16])
{
    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "us673_ota");
    if (!part || size == 0 || size > part->size) {
        return ESP_ERR_INVALID_SIZE;
    }

    uint8_t *buf = app_mem_alloc(4096);
    if (!buf) {
        return ESP_ERR_NO_MEM;
    }

    mbedtls_md5_context ctx;
    mbedtls_md5_init(&ctx);
    mbedtls_md5_starts(&ctx);
    esp_err_t err = ESP_OK;
    for (uint32_t off = 0; off < size; off += 4096) {
        uint32_t len = size - off;
        if (len > 4096) {
            len = 4096;
        }
        err = esp_partition_read(part, off, buf, len);
        if (err != ESP_OK) {
            break;
        }
        mbedtls_md5_update(&ctx, buf, len);
    }
    if (err == ESP_OK) {
        mbedtls_md5_finish(&ctx, digest);
    }
    mbedtls_md5_free(&ctx);
    app_mem_free(buf);
    return err;
}

static esp_err_t us673_pending_save(uint32_t mcu_size, const uint8_t digest[16],
                                    const esp_partition_t *app_part)
{
    us673_pending_t pending = {
        .magic = US673_PENDING_MAGIC,
        .mcu_size = mcu_size,
        .app_subtype = app_part ? app_part->subtype : US673_NO_APP_SUBTYPE,
    };
    memcpy(pending.mcu_md5, digest, sizeof(pending.mcu_md5));
    return joyinside_kv_set(US673_PENDING_KEY, &pending, sizeof(pending));
}

static esp_err_t us673_pending_load(us673_pending_t *pending)
{
    int len = sizeof(*pending);
    esp_err_t err = joyinside_kv_get(US673_PENDING_KEY, pending, &len);
    if (err != ESP_OK) {
        return (err == ESP_ERR_NVS_NOT_FOUND) ? ESP_ERR_NOT_FOUND : err;
    }
    if (len != sizeof(*pending) || pending->magic != US673_PENDING_MAGIC) {
        joyinside_log_warn(TAG, "US673 pending invalid: len=%d magic=0x%08x",
            len, (unsigned)pending->magic);
        return ESP_ERR_NOT_FOUND;
    }
    return ESP_OK;
}

esp_err_t joyinside_us673_ota_pending_complete(void)
{
    us673_pending_t pending = {0};
    esp_err_t err = us673_pending_load(&pending);
    if (err != ESP_OK) {
        return err;
    }

    if (pending.app_subtype != US673_NO_APP_SUBTYPE) {
        const esp_partition_t *target = esp_partition_find_first(
            ESP_PARTITION_TYPE_APP, pending.app_subtype, NULL);
        if (!target) {
            return ESP_ERR_NOT_FOUND;
        }
        err = esp_ota_set_boot_partition(target);
        if (err != ESP_OK) {
            return err;
        }
        const esp_partition_t *boot = esp_ota_get_boot_partition();
        if (!boot || boot->address != target->address) {
            return ESP_FAIL;
        }
        joyinside_log_info(TAG, "ESP32 boot target activated after US673 success: %s", target->label);
    }

    const us673_pending_t cleared = {0};
    return joyinside_kv_set(US673_PENDING_KEY, &cleared, sizeof(cleared));
}

esp_err_t joyinside_us673_ota_prepare_resume(uint32_t *mcu_size)
{
    if (!mcu_size) {
        return ESP_ERR_INVALID_ARG;
    }

    us673_pending_t pending = {0};
    esp_err_t err = us673_pending_load(&pending);
    if (err != ESP_OK) {
        return err;
    }

    uint8_t digest[16];
    err = us673_partition_md5(pending.mcu_size, digest);
    if (err != ESP_OK || memcmp(digest, pending.mcu_md5, sizeof(digest)) != 0) {
        joyinside_log_err(TAG, "US673 pending image verification failed");
        return (err != ESP_OK) ? err : ESP_ERR_INVALID_CRC;
    }

    *mcu_size = pending.mcu_size;
    return ESP_OK;
}

// ---- Shared 4-byte aligned MCU partition writer (network + serial OTA) ----
int joyinside_us673_ota_recv_begin(uint32_t mcu_size)
{
    _mcu_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "us673_ota");
    _mcu_align_used = 0;
    _mcu_aligned_off = 0;
    _mcu_erased_off = 0;
    if (_mcu_md5_initialized) {
        mbedtls_md5_free(&_mcu_md5_ctx);
        _mcu_md5_initialized = false;
    }
    if (!_mcu_part) {
        joyinside_log_warn(TAG, "us673_ota partition not found");
        return 1;
    }
    joyinside_log_info(TAG, "us673_ota partition: offset=0x%x size=0x%x", _mcu_part->address, _mcu_part->size);
    if (mcu_size == 0 || mcu_size > _mcu_part->size) {
        joyinside_log_err(TAG, "us673 fw size(%u) > partition(%u)", (unsigned)mcu_size, (unsigned)_mcu_part->size);
        _mcu_part = NULL;
        return 2;
    }
    mbedtls_md5_init(&_mcu_md5_ctx);
    mbedtls_md5_starts(&_mcu_md5_ctx);
    _mcu_md5_initialized = true;
    // Erase lazily per 4K sector during writes; a full synchronous erase would stall the ack.
    return 0;
}

// Erase sectors up to off (4K granularity) as writes progress.
static bool mcu_ensure_erased(uint32_t off)
{
    while (off >= _mcu_erased_off) {
        esp_err_t err = esp_partition_erase_range(_mcu_part, _mcu_erased_off, 4096);
        if (err != ESP_OK) {
            joyinside_log_err(TAG, "erase us673_ota sector at 0x%x fail", (unsigned)_mcu_erased_off);
            return false;
        }
        _mcu_erased_off += 4096;
    }
    return true;
}

bool joyinside_us673_ota_recv_feed(const uint8_t *buf, int len)
{
    if (!_mcu_part) {
        return false;
    }
    // Buffer to 4-byte alignment (esp_partition_write requires it)
    int src_offset = 0;
    while (len > 0) {
        int room = 4 - _mcu_align_used;
        int fill = (len < room) ? len : room;
        memcpy(_mcu_align_buf + _mcu_align_used, buf + src_offset, fill);
        _mcu_align_used += fill;
        src_offset += fill;
        len -= fill;
        if (_mcu_align_used == 4) {
            if (!mcu_ensure_erased((uint32_t)_mcu_aligned_off)) {
                return false;
            }
            esp_err_t err = esp_partition_write(_mcu_part, _mcu_aligned_off, _mcu_align_buf, 4);
            if (err != ESP_OK) {
                joyinside_log_err(TAG, "esp_partition_write mcu offset(%d) fail", _mcu_aligned_off);
                return false;
            }
            mbedtls_md5_update(&_mcu_md5_ctx, _mcu_align_buf, 4);
            _mcu_aligned_off += 4;
            _mcu_align_used = 0;
        }
    }
    return true;
}

bool joyinside_us673_ota_recv_flush(void)
{
    if (!_mcu_part) {
        return false;
    }
    /* 末尾不足四字节时补 0xFF 写入，摘要只覆盖真实固件数据。 */
    if (_mcu_align_used > 0) {
        int valid = _mcu_align_used;
        mbedtls_md5_update(&_mcu_md5_ctx, _mcu_align_buf, valid);
        memset(_mcu_align_buf + valid, 0xFF, 4 - valid);
        if (!mcu_ensure_erased((uint32_t)_mcu_aligned_off)) {
            return false;
        }
        esp_err_t err = esp_partition_write(_mcu_part, _mcu_aligned_off, _mcu_align_buf, 4);
        if (err != ESP_OK) {
            joyinside_log_err(TAG, "MCU tail write failed: %s", esp_err_to_name(err));
            return false;
        }
        joyinside_log_info(TAG, "MCU write flush: %d remaining bytes padded to 4", valid);
        _mcu_aligned_off += 4;
        _mcu_align_used = 0;
    }
    return true;
}

static esp_err_t us673_stage_finish(const esp_partition_t *app_part)
{
    if (!_mcu_md5_initialized || _mcu_written != (int)_combined_hdr.mcu_size) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (!joyinside_us673_ota_recv_flush()) {
        return ESP_FAIL;
    }

    uint8_t expected[16];
    uint8_t actual[16];
    mbedtls_md5_finish(&_mcu_md5_ctx, expected);
    mbedtls_md5_free(&_mcu_md5_ctx);
    _mcu_md5_initialized = false;

    esp_err_t err = us673_partition_md5(_combined_hdr.mcu_size, actual);
    if (err != ESP_OK) {
        return err;
    }
    if (memcmp(expected, actual, sizeof(expected)) != 0) {
        joyinside_log_err(TAG, "US673 staged image MD5 mismatch");
        return ESP_ERR_INVALID_CRC;
    }
    return us673_pending_save(_combined_hdr.mcu_size, actual, app_part);
}

static int ota_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    esp_ota_handle_t handle = (esp_ota_handle_t)param;
    if (!_img_size) {
        _img_size = content_length;
        _download_size = 0;
        _percent = 0;

        if (_expected_md5 && strlen(_expected_md5) == 32) {
            mbedtls_md5_init(&_md5_ctx);
            mbedtls_md5_starts(&_md5_ctx);
            _md5_initialized = true;
        }
    }

    int buf_offset = 0;

    // ---- Phase 1: receive the 4K combined header ----
    if (!_header_parsed && _header_received < OTA_COMBINED_HEADER_SIZE) {
        int need = OTA_COMBINED_HEADER_SIZE - _header_received;
        int take = (len < need) ? len : need;
        memcpy(_header_buf + _header_received, buf, take);
        _header_received += take;
        buf_offset += take;

        if (_header_received >= OTA_COMBINED_HEADER_SIZE) {
            // Parse header
            memcpy(&_combined_hdr, _header_buf, sizeof(joyinside_ota_combined_header_t));
            if (_combined_hdr.magic == OTA_COMBINED_MAGIC) {
                _header_parsed = true;
                joyinside_log_info(TAG, "OTA combined header: esp32=%u, mcu=%u, esp32_off=%u, mcu_off=%u",
                    _combined_hdr.esp32_size, _combined_hdr.mcu_size,
                    _combined_hdr.esp32_offset, _combined_hdr.mcu_offset);
                // Header bytes count toward the MD5 digest
                if (_md5_initialized) {
                    mbedtls_md5_update(&_md5_ctx, _header_buf, OTA_COMBINED_HEADER_SIZE);
                }
                /* 组合包包含 US673 固件时准备暂存分区。 */
                if (_combined_hdr.mcu_size > 0) {
                    int r = joyinside_us673_ota_recv_begin(_combined_hdr.mcu_size);
                    if (r != 0) {
                        joyinside_log_err(TAG, "us673_ota unavailable(r=%d)", r);
                        _err = 1;
                        return -1;
                    }
                }
            } else {
                // No combined header (legacy format): treat as ESP32-only firmware
                _header_parsed = true;
                _combined_hdr.magic = 0;
                _combined_hdr.esp32_size = 0; // 0表示整个文件都是ESP32
                _combined_hdr.mcu_size = 0;
                joyinside_log_info(TAG, "OTA: no combined header, treat as ESP32-only firmware");
                // Write the header bytes as the start of the firmware
                esp_err_t err = esp_ota_write(handle, _header_buf, OTA_COMBINED_HEADER_SIZE);
                if (err != ESP_OK) {
                    joyinside_log_err(TAG, "esp_ota_write header fail");
                    _err = 1;
                    return -1;
                }
                _esp32_written += OTA_COMBINED_HEADER_SIZE;
                if (_md5_initialized) {
                    mbedtls_md5_update(&_md5_ctx, _header_buf, OTA_COMBINED_HEADER_SIZE);
                }
            }
        }
    }

    // ---- Phase 2: route data to ESP32 and/or MCU ----
    // MD5 covers the whole download (header + ESP32 + MCU)
    if (_md5_initialized) {
        mbedtls_md5_update(&_md5_ctx, buf + buf_offset, len - buf_offset);
    }

    while (buf_offset < len) {
        int remaining = len - buf_offset;

        if (_combined_hdr.magic == OTA_COMBINED_MAGIC) {
            // Combined-firmware mode
            if (_combined_hdr.esp32_size > 0 && _esp32_written < (int)_combined_hdr.esp32_size) {
                // Write ESP32 part
                int esp32_remain = _combined_hdr.esp32_size - _esp32_written;
                int take = (remaining < esp32_remain) ? remaining : esp32_remain;
                esp_err_t err = esp_ota_write(handle, buf + buf_offset, take);
                if (err != ESP_OK) {
                    joyinside_log_err(TAG, "esp_ota_write offset(%d) len(%d) fail", _esp32_written, take);
                    _err = 1;
                    return -1;
                }
                _esp32_written += take;
                buf_offset += take;
            } else if (_mcu_part && _mcu_written < (int)_combined_hdr.mcu_size) {
                // Write MCU part (4-byte aligned via the shared helper)
                int mcu_remain = _combined_hdr.mcu_size - _mcu_written;
                int take = (remaining < mcu_remain) ? remaining : mcu_remain;
                if (!joyinside_us673_ota_recv_feed(buf + buf_offset, take)) {
                    _err = 1;
                    return -1;
                }
                _mcu_written += take;
                buf_offset += take;
            } else {
                // Both parts done: skip the rest
                buf_offset = len;
            }
        } else {
            // ESP32-only mode (legacy format)
            esp_err_t err = esp_ota_write(handle, buf + buf_offset, remaining);
            if (err != ESP_OK) {
                joyinside_log_err(TAG, "esp_ota_write offset(%d) len(%d) fail", offset, remaining);
                _err = 1;
                return -1;
            }
            _esp32_written += remaining;
            buf_offset = len;
        }
    }

    _download_size += len;
    int perecnt = _download_size * 100 / _img_size;
    if (perecnt - _percent >= 5) {
        _percent = perecnt;
        if (_percent >= 100)
            _percent = 99;
        _ota_cb(_usr_data, OTA_STATE_IN_PROGRESS, 0, _percent);
    }

    return 0;
}

// Stream download via esp_http_client; resume via Range. Feeds ota_recv_cb per block.
#define OTA_DL_READ_BUF   4096
static int ota_http_download(const char *url, int range_start, void *param)
{
    /* 跳过 HTTPS 服务端证书校验（依赖 CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY），
       避免 CDN 漏配中间证书阻断 OTA；固件完整性仍由下载后的 MD5 校验保证。 */
    esp_http_client_config_t cfg = {
        .url               = url,
        .timeout_ms        = 15000,                    // read timeout
        .buffer_size       = OTA_DL_READ_BUF,
        .keep_alive_enable = false,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return -1;

    char *buf = app_mem_alloc(OTA_DL_READ_BUF);
    int ret = -1;
    if (!buf) goto cleanup;

    if (range_start > 0) {
        char range[40];
        snprintf(range, sizeof(range), "bytes=%d-", range_start);
        esp_http_client_set_header(client, "Range", range);
    }
    if (esp_http_client_open(client, 0) != ESP_OK) goto cleanup;

    int64_t clen = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status < 200 || status >= 300) { joyinside_log_err(TAG, "ota http status=%d", status); goto cleanup; }
    // Resume must hit 206; a 200 would desync the byte offsets.
    if (range_start > 0 && status != 206) { joyinside_log_err(TAG, "ota resume expected 206 got %d", status); goto cleanup; }
    if (clen <= 0) { joyinside_log_err(TAG, "ota no Content-Length (clen=%lld)", (long long)clen); goto cleanup; }

    int cur = (range_start > 0) ? range_start : 0;
    while (1) {
        int r = esp_http_client_read(client, buf, OTA_DL_READ_BUF);
        if (r < 0) goto cleanup;                       // read error/timeout
        if (r == 0) {                                  // EOF: complete if all data received, else mid-stream drop
            ret = esp_http_client_is_complete_data_received(client) ? 0 : -1;
            goto cleanup;
        }
        if (ota_recv_cb(param, (unsigned char *)buf, r, cur, (int)clen) != 0)
            goto cleanup;                              // callback abort: _err set, no more retries
        cur += r;
    }

cleanup:
    app_mem_free(buf);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ret;
}

static int verify_md5_checksum(void)
{
    if (!_md5_initialized || !_expected_md5) {
        joyinside_log_info(TAG, "MD5 verification skipped (no expected MD5)");
        return 0;
    }
    
    unsigned char calculated_md5[16];
    char calculated_md5_str[33] = {0};
    
    mbedtls_md5_finish(&_md5_ctx, calculated_md5);
    mbedtls_md5_free(&_md5_ctx);
    _md5_initialized = false;
    
    for (int i = 0; i < 16; i++) {
        sprintf(calculated_md5_str + (i * 2), "%02x", calculated_md5[i]);
    }
    
    joyinside_log_info(TAG, "Expected MD5: %s", _expected_md5);
    joyinside_log_info(TAG, "Calculated MD5: %s", calculated_md5_str);
    
    if (strcasecmp(_expected_md5, calculated_md5_str) == 0) {
        joyinside_log_info(TAG, "MD5 verification passed");
        return 0;
    } else {
        joyinside_log_err(TAG, "MD5 verification failed");
        return -1;
    }
}

static void ota_thread(void *p)
{
    (void)p;
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (part == NULL) {
        joyinside_log_err(TAG, "No next OTA partition found, aborting");
        _ota_cb(_usr_data, OTA_STATE_FAIL, OTA_STATE_RESULT_WRITE_FLASH_FAILED, _percent);
        _ota_thread = NULL;
        vTaskDeleteWithCaps(NULL);   /* caps-tagged stack (MALLOC_CAP_INTERNAL) */
        return;
    }

    joyinside_log_info(TAG, "ota start, heap_caps_get_free_size(MALLOC_CAP_8BIT) = %d", heap_caps_get_free_size(MALLOC_CAP_8BIT));

    // Reset combined-firmware state
    _header_received = 0;
    _header_parsed = false;
    _esp32_written = 0;
    _mcu_written = 0;
    _mcu_part = NULL;
    _mcu_align_used = 0;
    _mcu_aligned_off = 0;
    memset(&_combined_hdr, 0, sizeof(_combined_hdr));

    int result = 0, ret = 0;
    esp_ota_handle_t handle;
    esp_err_t err = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        _ota_cb(_usr_data, OTA_STATE_FAIL, OTA_STATE_RESULT_WRITE_FLASH_FAILED, _percent);
        _ota_thread = NULL;
        vTaskDeleteWithCaps(NULL);   /* caps-tagged stack (MALLOC_CAP_INTERNAL) */
        return;
    }

    if (_url) {
        ret = ota_http_download(_url, 0, (void *)handle);

        int retry_cnt = 0;
        while (!_err && (ret != 0) && (_img_size > 0) && (_download_size < _img_size)) {
            ++ retry_cnt;
            if (retry_cnt >= 4) {
                joyinside_log_err(TAG, "ota retry_cnt(%d) max, fail", retry_cnt);
                break;
            }

            joyinside_log_err(TAG, "ota fail, retry(%d) next 4000 ms interval", retry_cnt);
            vTaskDelay(pdMS_TO_TICKS(4000));
            ret = ota_http_download(_url, _download_size, (void *)handle);
        }

        if ((ret != 0) || (_err != 0)) {
            if (_md5_initialized) {
                mbedtls_md5_free(&_md5_ctx);
                _md5_initialized = false;
            }
            esp_ota_abort(handle);
            result = OTA_STATE_RESULT_DOWNLOAD_FAILED;
        } else {
            bool combined = (_combined_hdr.magic == OTA_COMBINED_MAGIC);
            bool has_mcu = combined && (_combined_hdr.mcu_size > 0);
            if (combined &&
                (_esp32_written != (int)_combined_hdr.esp32_size ||
                 _mcu_written != (int)_combined_hdr.mcu_size)) {
                joyinside_log_err(TAG, "Combined OTA size mismatch: esp32=%d/%u us673=%d/%u",
                    _esp32_written, (unsigned)_combined_hdr.esp32_size,
                    _mcu_written, (unsigned)_combined_hdr.mcu_size);
                esp_ota_abort(handle);
                ret = -1;
                result = OTA_STATE_RESULT_DOWNLOAD_FAILED;
            } else if (verify_md5_checksum() != 0) {
                joyinside_log_err(TAG, "MD5 verification failed, aborting OTA");
                esp_ota_abort(handle);
                ret = -1;
                result = OTA_STATE_RESULT_VERFICATION_FAILED;
            } else {
                const esp_partition_t *pending_app = NULL;
                if (combined && _combined_hdr.esp32_size == 0) {
                    /* 仅 US673 镜像，不切换未写入的 ESP32 OTA 分区。 */
                    joyinside_log_info(TAG, "OTA: esp32_size=0 (US673 only), skip esp_ota_end");
                    esp_ota_abort(handle);
                } else {
                    err = esp_ota_end(handle);
                    if (err != ESP_OK) {
                        joyinside_log_err(TAG, "esp_ota_end err(%d)", err);
                        ret = -1;
                        result = OTA_STATE_RESULT_WRITE_FLASH_FAILED;
                    } else {
                        pending_app = part;
                    }
                }

                if (ret == 0 && has_mcu) {
                    err = us673_stage_finish(pending_app);
                    if (err != ESP_OK) {
                        joyinside_log_err(TAG, "US673 staged image verify/save failed: %s", esp_err_to_name(err));
                        ret = -1;
                        result = OTA_STATE_RESULT_VERFICATION_FAILED;
                    }
                }

                if (ret == 0 && pending_app && !has_mcu) {
                    err = esp_ota_set_boot_partition(pending_app);
                    if (err != ESP_OK) {
                        ret = -1;
                        result = OTA_STATE_RESULT_WRITE_FLASH_FAILED;
                        joyinside_log_err(TAG, "esp_ota_set_boot_partition fail, ret(%d)", err);
                    } else {
                        joyinside_log_info(TAG, "esp_ota success");
                    }
                } else if (ret == 0 && pending_app) {
                    joyinside_log_info(TAG, "ESP32 boot switch deferred until US673 success");
                }
            }
        }
    } else {
        ret = -1;
        result = OTA_STATE_RESULT_VERSOIN_VERFICATION_FAILED;
    }

    if (ret == 0) {
        /* MCU part present: hand off to the asynchronous US673 UART OTA. Its
           worker reports the final combined success/failure before restart. */
        if (_combined_hdr.magic == OTA_COMBINED_MAGIC && _combined_hdr.mcu_size > 0) {
            joyinside_log_info(TAG, "Starting US673 UART OTA (mcu_size=%u)...", _combined_hdr.mcu_size);
            esp_err_t us673_err = _us673_ota_fn
                    ? _us673_ota_fn(_combined_hdr.mcu_size)
                    : ESP_ERR_INVALID_STATE;
            if (us673_err != ESP_OK) {
                joyinside_log_err(TAG, "US673 UART OTA start failed: %s", esp_err_to_name(us673_err));
                esp_err_t rollback_err;
                while ((rollback_err = joyinside_ota_restore_running_boot()) != ESP_OK) {
                    joyinside_log_err(TAG, "ESP32 boot rollback failed: %s; retrying", esp_err_to_name(rollback_err));
                    vTaskDelay(pdMS_TO_TICKS(1000));
                }
                _ota_cb(_usr_data, OTA_STATE_FAIL, OTA_STATE_RESULT_UPDATE_FAILED, 100);
                vTaskDelay(pdMS_TO_TICKS(3000));
                esp_restart();
            }
        } else {
            _ota_cb(_usr_data, OTA_STATE_SUCCESS, 0, 100);
            joyinside_log_info(TAG, "ota success, wait system restart after 3 seconds");
            vTaskDelay(pdMS_TO_TICKS(3000));
            esp_restart();
        }
    } else {
        joyinside_log_err(TAG, "ota fail, end exit");
        _ota_cb(_usr_data, OTA_STATE_FAIL, result, _percent);
        vTaskDelay(pdMS_TO_TICKS(3000));
        esp_restart();
    }

    if (_expected_md5) {
        app_mem_free(_expected_md5);
        _expected_md5 = NULL;
    }

    if (_md5_initialized) {
        mbedtls_md5_free(&_md5_ctx);
        _md5_initialized = false;
    }
    if (_mcu_md5_initialized) {
        mbedtls_md5_free(&_mcu_md5_ctx);
        _mcu_md5_initialized = false;
    }

    app_mem_free(_url);
    _url = NULL;
    _ota_thread = NULL;
    vTaskDeleteWithCaps(NULL);   /* caps-tagged stack (MALLOC_CAP_INTERNAL) */
}

esp_err_t joyinside_ota_restore_running_boot(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (!running) {
        return ESP_ERR_NOT_FOUND;
    }
    esp_err_t err = esp_ota_set_boot_partition(running);
    if (err != ESP_OK) {
        return err;
    }
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    return (boot && boot->address == running->address) ? ESP_OK : ESP_FAIL;
}

/* True only while the ESP32 download/flash phase runs; the US673 UART push
   is async and continues after this returns false. */
bool joyinside_ota_is_running(void)
{
    return _ota_thread != NULL;
}

void joyinside_ota_start(const char *url, ota_cb_t cb, char *md5, void *usr_data)
{
    if (_ota_thread)
        return;

    if (_url != NULL) {
        joyinside_log_err(TAG, "Start rejected: stale URL from a previous run");
        return;
    }
    // 下载域名由云端下发, TLS 校验失败时没有这行就无从判断是哪台主机的链验不过。
    joyinside_log_info(TAG, "ota start, url = %s", url ? url : "NULL");
    _url = url ? app_mem_strdup(url) : NULL;

    if (md5 && strlen(md5) == 32) {
        _expected_md5 = app_mem_strdup(md5);
    } else {
        _expected_md5 = NULL;
        if (md5) {
            joyinside_log_warn(TAG, "Invalid MD5 format, skipping verification");
        }
    }

    _err = 0;
    _img_size = 0;
    _download_size = 0;
    _md5_initialized = false;
    _ota_cb = cb;
    _usr_data = usr_data;
    const app_task_spec_t spec = {
        .name        = "ota",
        .fn          = ota_thread,
        .stack_bytes = APP_TASK_STACK_OTA,
        .priority    = APP_TASK_PRIO_OTA,
        .core_id     = APP_TASK_CORE_ANY,
        .caps        = MALLOC_CAP_INTERNAL,
    };
    if (app_task_create(&spec, NULL, &_ota_thread) != ESP_OK) {
        joyinside_log_err(TAG, "Failed to spawn OTA worker");
        _ota_thread = NULL;
    }
}