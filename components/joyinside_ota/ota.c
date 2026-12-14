#include <assert.h>
#include <string.h>
#include <stdbool.h>
#include "esp_system.h"
#include "esp_mac.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"

#include "esp_http_client.h"   // 固件下载改用 esp-idf 官方 HTTP 客户端(替代自撸 hal_http, 提速去卡)
#include "joyinside_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "nvs.h"
#include "joyinside_kv.h"
#include "ota.h"

#include "mbedtls/md5.h"

static void *_ota_thread;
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

// ---- US673 OTA回调(由外部注册) ----
static us673_ota_start_fn _us673_ota_fn;

void ota_register_us673_ota(us673_ota_start_fn fn)
{
    _us673_ota_fn = fn;
}

// ---- 拼合固件header解析状态 ----
static uint8_t _header_buf[OTA_COMBINED_HEADER_SIZE];
static int _header_received;        // 已接收header字节数
static bool _header_parsed;         // header已解析
static ota_combined_header_t _combined_hdr;
static int _esp32_written;          // ESP32部分已写字节数
static int _mcu_written;            // MCU部分已写字节数
static const esp_partition_t *_mcu_part;  // us673_ota分区
static uint8_t _mcu_align_buf[4];         // MCU写入4字节对齐缓冲
static int _mcu_align_used;               // 对齐缓冲已用字节数
static int _mcu_aligned_off;              // 已对齐写入的flash偏移
static uint32_t _mcu_erased_off;          // 已擦除到的偏移(4K对齐); 顺序写入时按扇区惰性擦
static mbedtls_md5_context _mcu_md5_ctx;
static bool _mcu_md5_initialized;

#define US673_PENDING_KEY       "us673_pending"
#define US673_PENDING_MAGIC     0x31544F55u
#define US673_NO_APP_SUBTYPE    0xFFu

typedef struct {
    uint32_t magic;
    uint32_t mcu_size;
    uint8_t mcu_md5[16];
    uint8_t app_subtype;
    uint8_t reserved[3];
} us673_pending_t;

static int us673_partition_md5(uint32_t size, uint8_t digest[16])
{
    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "us673_ota");
    if (!part || size == 0 || size > part->size) return ESP_ERR_INVALID_SIZE;

    uint8_t *buf = malloc(4096);
    if (!buf) return ESP_ERR_NO_MEM;

    mbedtls_md5_context ctx;
    mbedtls_md5_init(&ctx);
    mbedtls_md5_starts(&ctx);
    int err = ESP_OK;
    for (uint32_t off = 0; off < size; off += 4096) {
        uint32_t len = size - off;
        if (len > 4096) len = 4096;
        err = esp_partition_read(part, off, buf, len);
        if (err != ESP_OK) break;
        mbedtls_md5_update(&ctx, buf, len);
    }
    if (err == ESP_OK) mbedtls_md5_finish(&ctx, digest);
    mbedtls_md5_free(&ctx);
    free(buf);
    return err;
}

static int us673_pending_load(us673_pending_t *pending)
{
    int len = sizeof(*pending);
    int err = joyinside_kv_get(US673_PENDING_KEY, pending, &len);
    if (err != ESP_OK) return (err == ESP_ERR_NVS_NOT_FOUND) ? ESP_ERR_NOT_FOUND : err;
    if (len != sizeof(*pending) || pending->magic != US673_PENDING_MAGIC) {
        joyinside_log_warn("US673 pending invalid: len=%d magic=0x%08x", len, (unsigned)pending->magic);
        return ESP_ERR_NOT_FOUND;
    }
    return ESP_OK;
}

static int us673_pending_save(uint32_t size, const uint8_t digest[16], const esp_partition_t *app_part)
{
    us673_pending_t pending = {
        .magic = US673_PENDING_MAGIC,
        .mcu_size = size,
        .app_subtype = app_part ? app_part->subtype : US673_NO_APP_SUBTYPE,
    };
    memcpy(pending.mcu_md5, digest, sizeof(pending.mcu_md5));
    return joyinside_kv_set(US673_PENDING_KEY, &pending, sizeof(pending));
}

int ota_us673_prepare_resume(uint32_t *mcu_size)
{
    if (!mcu_size) return ESP_ERR_INVALID_ARG;
    us673_pending_t pending = {0};
    int err = us673_pending_load(&pending);
    if (err != ESP_OK) return err;

    uint8_t digest[16];
    err = us673_partition_md5(pending.mcu_size, digest);
    if (err != ESP_OK || memcmp(digest, pending.mcu_md5, sizeof(digest)) != 0) {
        joyinside_log_err("US673 pending image verification failed");
        return (err != ESP_OK) ? err : ESP_ERR_INVALID_CRC;
    }
    *mcu_size = pending.mcu_size;
    return ESP_OK;
}

int ota_us673_pending_complete(void)
{
    us673_pending_t pending = {0};
    int err = us673_pending_load(&pending);
    if (err != ESP_OK) return err;

    if (pending.app_subtype != US673_NO_APP_SUBTYPE) {
        const esp_partition_t *target = esp_partition_find_first(
            ESP_PARTITION_TYPE_APP, pending.app_subtype, NULL);
        if (!target) return ESP_ERR_NOT_FOUND;
        err = esp_ota_set_boot_partition(target);
        if (err != ESP_OK) return err;
        const esp_partition_t *boot = esp_ota_get_boot_partition();
        if (!boot || boot->address != target->address) return ESP_FAIL;
        joyinside_log_info("ESP32 boot target activated after US673 success: %s", target->label);
    }

    const us673_pending_t cleared = {0};
    return joyinside_kv_set(US673_PENDING_KEY, &cleared, sizeof(cleared));
}

// ---- us673_ota分区对齐写入共享helper (网络OTA与串口本地OTA复用, 声明见ota.h) ----
int us673_ota_recv_begin(uint32_t mcu_size)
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
        joyinside_log_warn("us673_ota partition not found");
        return 1;
    }
    joyinside_log_info("us673_ota partition: offset=0x%x size=0x%x", _mcu_part->address, _mcu_part->size);
    if (mcu_size == 0 || mcu_size > _mcu_part->size) {
        joyinside_log_err("us673 fw size(%u) invalid, partition(%u)", (unsigned)mcu_size, (unsigned)_mcu_part->size);
        _mcu_part = NULL;
        return 2;
    }
    mbedtls_md5_init(&_mcu_md5_ctx);
    mbedtls_md5_starts(&_mcu_md5_ctx);
    _mcu_md5_initialized = true;
    // 不在此处一次性擦除整块: 几 MB 同步擦会长时间阻塞本命令的 ack(设备繁忙/flash 争用时 wall-clock 可达数秒→
    // 上位机 BEGIN 等待超时)。改为 feed/flush 时按 4K 扇区惰性擦(顺序写入, 写到某扇区前才擦它), 把擦除成本
    // 摊到整个传输过程, 每帧只多几十 ms, 被逐帧 ack 节奏吸收。
    return 0;
}

// 顺序写入时按需擦除: 确保偏移 off 所在的 4K 扇区已擦除(尚未擦到则逐扇区补擦)。
static bool mcu_ensure_erased(uint32_t off)
{
    while (off >= _mcu_erased_off) {
        esp_err_t err = esp_partition_erase_range(_mcu_part, _mcu_erased_off, 4096);
        if (err != ESP_OK) {
            joyinside_log_err("erase us673_ota sector at 0x%x fail", (unsigned)_mcu_erased_off);
            return false;
        }
        _mcu_erased_off += 4096;
    }
    return true;
}

bool us673_ota_recv_feed(const uint8_t *buf, int len)
{
    if (!_mcu_part) {
        return false;
    }
    // 累积数据到_mcu_align_buf, 满4字节才写入flash(esp_partition_write要求4字节对齐)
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
                joyinside_log_err("esp_partition_write mcu offset(%d) fail", _mcu_aligned_off);
                return false;
            }
            mbedtls_md5_update(&_mcu_md5_ctx, _mcu_align_buf, 4);
            _mcu_aligned_off += 4;
            _mcu_align_used = 0;
        }
    }
    return true;
}

bool us673_ota_recv_flush(void)
{
    if (!_mcu_part) return false;
    if (_mcu_align_used > 0) {
        int valid = _mcu_align_used;
        mbedtls_md5_update(&_mcu_md5_ctx, _mcu_align_buf, valid);
        memset(_mcu_align_buf + valid, 0xFF, 4 - valid);
        if (!mcu_ensure_erased((uint32_t)_mcu_aligned_off)) return false;
        esp_err_t err = esp_partition_write(_mcu_part, _mcu_aligned_off, _mcu_align_buf, 4);
        if (err != ESP_OK) {
            joyinside_log_err("MCU tail write failed: %s", esp_err_to_name(err));
            return false;
        }
        joyinside_log_info("MCU write flush: %d remaining bytes padded to 4", valid);
        _mcu_aligned_off += 4;
        _mcu_align_used = 0;
    }
    return true;
}

static int us673_stage_finish(const esp_partition_t *app_part)
{
    if (!_mcu_md5_initialized || _mcu_written != (int)_combined_hdr.mcu_size) return ESP_ERR_INVALID_SIZE;
    if (!us673_ota_recv_flush()) return ESP_FAIL;

    uint8_t expected[16];
    uint8_t actual[16];
    mbedtls_md5_finish(&_mcu_md5_ctx, expected);
    mbedtls_md5_free(&_mcu_md5_ctx);
    _mcu_md5_initialized = false;

    int err = us673_partition_md5(_combined_hdr.mcu_size, actual);
    if (err != ESP_OK) return err;
    if (memcmp(expected, actual, sizeof(expected)) != 0) {
        joyinside_log_err("US673 staged image MD5 mismatch");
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

    // ---- 阶段1: 接收4K header ----
    if (!_header_parsed && _header_received < OTA_COMBINED_HEADER_SIZE) {
        int need = OTA_COMBINED_HEADER_SIZE - _header_received;
        int take = (len < need) ? len : need;
        memcpy(_header_buf + _header_received, buf, take);
        _header_received += take;
        buf_offset += take;

        if (_header_received >= OTA_COMBINED_HEADER_SIZE) {
            // 解析header
            memcpy(&_combined_hdr, _header_buf, sizeof(ota_combined_header_t));
            if (_combined_hdr.magic == OTA_COMBINED_MAGIC) {
                _header_parsed = true;
                joyinside_log_info("OTA combined header: esp32=%u, mcu=%u, esp32_off=%u, mcu_off=%u",
                    _combined_hdr.esp32_size, _combined_hdr.mcu_size,
                    _combined_hdr.esp32_offset, _combined_hdr.mcu_offset);
                // header数据也纳入MD5校验
                if (_md5_initialized) {
                    mbedtls_md5_update(&_md5_ctx, _header_buf, OTA_COMBINED_HEADER_SIZE);
                }
                // 拼合包含US673固件时准备暂存分区
                if (_combined_hdr.mcu_size > 0) {
                    int r = us673_ota_recv_begin(_combined_hdr.mcu_size);
                    if (r != 0) {
                        joyinside_log_err("us673_ota unavailable(r=%d)", r);
                        _err = 1;
                        return -1;
                    }
                }
            } else {
                // 不是拼合固件(老格式), 按纯ESP32 OTA处理
                _header_parsed = true;
                _combined_hdr.magic = 0;
                _combined_hdr.esp32_size = 0; // 0表示整个文件都是ESP32
                _combined_hdr.mcu_size = 0;
                joyinside_log_info("OTA: no combined header, treat as ESP32-only firmware");
                // 把已接收的header数据当作固件开头写入
                esp_err_t err = esp_ota_write(handle, _header_buf, OTA_COMBINED_HEADER_SIZE);
                if (err != ESP_OK) {
                    joyinside_log_err("esp_ota_write header fail");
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

    // ---- 阶段2: 分流写入ESP32/MCU ----
    // MD5校验覆盖整个下载文件(header+ESP32+MCU), 对所有接收数据统一更新
    if (_md5_initialized) {
        mbedtls_md5_update(&_md5_ctx, buf + buf_offset, len - buf_offset);
    }

    while (buf_offset < len) {
        int remaining = len - buf_offset;

        if (_combined_hdr.magic == OTA_COMBINED_MAGIC) {
            // 拼合固件模式
            if (_combined_hdr.esp32_size > 0 && _esp32_written < (int)_combined_hdr.esp32_size) {
                // 写ESP32部分
                int esp32_remain = _combined_hdr.esp32_size - _esp32_written;
                int take = (remaining < esp32_remain) ? remaining : esp32_remain;
                esp_err_t err = esp_ota_write(handle, buf + buf_offset, take);
                if (err != ESP_OK) {
                    joyinside_log_err("esp_ota_write offset(%d) len(%d) fail", _esp32_written, take);
                    _err = 1;
                    return -1;
                }
                _esp32_written += take;
                buf_offset += take;
            } else if (_mcu_part && _mcu_written < (int)_combined_hdr.mcu_size) {
                // 写MCU部分(4字节对齐累积由共享helper处理)
                int mcu_remain = _combined_hdr.mcu_size - _mcu_written;
                int take = (remaining < mcu_remain) ? remaining : mcu_remain;
                if (!us673_ota_recv_feed(buf + buf_offset, take)) {
                    _err = 1;
                    return -1;
                }
                _mcu_written += take;
                buf_offset += take;
            } else {
                // 都写完了, 跳过剩余
                buf_offset = len;
            }
        } else {
            // 纯ESP32模式(老格式或header解析失败后已写入header)
            esp_err_t err = esp_ota_write(handle, buf + buf_offset, remaining);
            if (err != ESP_OK) {
                joyinside_log_err("esp_ota_write offset(%d) len(%d) fail", offset, remaining);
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

// esp-idf 官方 esp_http_client 流式下载(替代自撸 hal_http): range_start=0 整取(首次); >0 用 Range 断点续传。
// 每读一块喂 ota_recv_cb(其内解析拼合头/写 esp_ota/累加 MD5)。返回 0=本段干净下完(EOF 数据完整);
// <0 = 连接失败/读错误/回调中止(写失败 _err=1)。网络断由外层重试循环按 _download_size 续传。
#define OTA_DL_READ_BUF   4096
static int ota_http_download(const char *url, int range_start, void *param)
{
    esp_http_client_config_t cfg = {
        .url               = url,
        .timeout_ms        = 15000,                    // 与旧实现读超时对齐
        .buffer_size       = OTA_DL_READ_BUF,
        // 按产品要求 OTA 不校验服务器证书链: 不挂 CA/bundle, 由 CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY=y
        // 让 esp-tls 落到 MBEDTLS_SSL_VERIFY_NONE; 该配置缺失时握手会报 "No server verification option set"。
        .keep_alive_enable = false,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return -1;

    char *buf = malloc(OTA_DL_READ_BUF);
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
    if (status < 200 || status >= 300) { joyinside_log_err("ota http status=%d", status); goto cleanup; }
    // 续传必须命中 206; 若服务端忽略 Range 从头发 200 会与已写字节错位, 判失败让外层放弃(避免刷入错位数据)。
    if (range_start > 0 && status != 206) { joyinside_log_err("ota resume expected 206 got %d", status); goto cleanup; }
    if (clen <= 0) { joyinside_log_err("ota no Content-Length (clen=%lld)", (long long)clen); goto cleanup; }

    int cur = (range_start > 0) ? range_start : 0;
    while (1) {
        int r = esp_http_client_read(client, buf, OTA_DL_READ_BUF);
        if (r < 0) goto cleanup;                       // 读错误/超时
        if (r == 0) {                                  // 连接结束: 数据齐=下完; 否则=中途断开(外层续传)
            ret = esp_http_client_is_complete_data_received(client) ? 0 : -1;
            goto cleanup;
        }
        if (ota_recv_cb(param, (unsigned char *)buf, r, cur, (int)clen) != 0)
            goto cleanup;                              // 回调中止(写失败): _err 已置, 外层不再重试
        cur += r;
    }

cleanup:
    free(buf);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ret;
}

static int verify_md5_checksum(void)
{
    if (!_md5_initialized || !_expected_md5) {
        joyinside_log_info("MD5 verification skipped (no expected MD5)");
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
    
    joyinside_log_info("Expected MD5: %s", _expected_md5);
    joyinside_log_info("Calculated MD5: %s", calculated_md5_str);
    
    if (strcasecmp(_expected_md5, calculated_md5_str) == 0) {
        joyinside_log_info("MD5 verification passed");
        return 0;
    } else {
        joyinside_log_err("MD5 verification failed");
        return -1;
    }
}

static void ota_thread(void *p)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    assert(part != NULL);

    joyinside_log_info("ota start, heap_caps_get_free_size(MALLOC_CAP_8BIT) = %d", heap_caps_get_free_size(MALLOC_CAP_8BIT));

    // 初始化拼合固件状态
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
    assert(err == ESP_OK);

    if (_url) {
        ret = ota_http_download(_url, 0, (void *)handle);

        int retry_cnt = 0;
        while (!_err && (ret != 0) && (_img_size > 0) && (_download_size < _img_size)) {
            ++ retry_cnt;
            if (retry_cnt >= 4) {
                joyinside_log_err("ota retry_cnt(%d) max, fail", retry_cnt);
                break;
            }

            joyinside_log_err("ota fail, retry(%d) next 4000 ms interval", retry_cnt);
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
            if (combined && (_esp32_written != (int)_combined_hdr.esp32_size ||
                             _mcu_written != (int)_combined_hdr.mcu_size)) {
                joyinside_log_err("Combined OTA size mismatch: esp32=%d/%u us673=%d/%u",
                    _esp32_written, (unsigned)_combined_hdr.esp32_size,
                    _mcu_written, (unsigned)_combined_hdr.mcu_size);
                esp_ota_abort(handle);
                ret = -1;
                result = OTA_STATE_RESULT_DOWNLOAD_FAILED;
            } else if (verify_md5_checksum() != 0) {
                joyinside_log_err("MD5 verification failed, aborting OTA");
                esp_ota_abort(handle);
                ret = -1;
                result = OTA_STATE_RESULT_VERFICATION_FAILED;
            } else {
                const esp_partition_t *pending_app = NULL;
                if (combined && _combined_hdr.esp32_size == 0) {
                    joyinside_log_info("OTA: esp32_size=0 (US673 only), skip esp_ota_end");
                    esp_ota_abort(handle);
                } else {
                    err = esp_ota_end(handle);
                    if (err != ESP_OK) {
                        joyinside_log_err("esp_ota_end err(%d)", err);
                        ret = -1;
                        result = OTA_STATE_RESULT_WRITE_FLASH_FAILED;
                    } else {
                        pending_app = part;
                    }
                }

                if (ret == 0 && has_mcu) {
                    err = us673_stage_finish(pending_app);
                    if (err != ESP_OK) {
                        joyinside_log_err("US673 staged image verify/save failed: %s", esp_err_to_name(err));
                        ret = -1;
                        result = OTA_STATE_RESULT_VERFICATION_FAILED;
                    }
                }

                if (ret == 0 && pending_app && !has_mcu) {
                    err = esp_ota_set_boot_partition(pending_app);
                    if (err != ESP_OK) {
                        ret = -1;
                        result = OTA_STATE_RESULT_WRITE_FLASH_FAILED;
                        joyinside_log_err("esp_ota_set_boot_partition fail, ret(%d)", err);
                    } else {
                        joyinside_log_info("esp_ota success");
                    }
                } else if (ret == 0 && pending_app) {
                    joyinside_log_info("ESP32 boot switch deferred until US673 success");
                }
            }
        }
    } else {
        ret = -1;
        result = OTA_STATE_RESULT_VERSOIN_VERFICATION_FAILED;
    }

    if (ret == 0) {
        // 如果有MCU固件, 启动US673串口升级
        if (_combined_hdr.magic == OTA_COMBINED_MAGIC && _combined_hdr.mcu_size > 0) {
            joyinside_log_info("Starting US673 UART OTA (mcu_size=%u)...", _combined_hdr.mcu_size);
            err = _us673_ota_fn ? _us673_ota_fn(_combined_hdr.mcu_size) : ESP_ERR_INVALID_STATE;
            if (err != ESP_OK) {
                joyinside_log_err("US673 UART OTA start failed: %s", esp_err_to_name(err));
                esp_err_t rollback_err = ESP_FAIL;
                for (int i = 0; i < 3 && rollback_err != ESP_OK; i++) {
                    rollback_err = ota_restore_running_boot();
                    if (rollback_err != ESP_OK) vTaskDelay(pdMS_TO_TICKS(100));
                }
                if (rollback_err != ESP_OK) {
                    joyinside_log_err("ESP32 boot rollback failed: %s", esp_err_to_name(rollback_err));
                }
                _ota_cb(_usr_data, OTA_STATE_FAIL, OTA_STATE_RESULT_UPDATE_FAILED, 100);
                ret = -1;
            } else {
                joyinside_log_info("US673 UART OTA task started");
            }
        } else {
            _ota_cb(_usr_data, OTA_STATE_SUCCESS, 0, 100);
            joyinside_log_info("ota success, wait system restart after 3 seconds");
            vTaskDelay(pdMS_TO_TICKS(3000));
            esp_restart();
        }
    } else {
        joyinside_log_err("ota fail, end exit");
        _ota_cb(_usr_data, OTA_STATE_FAIL, result, _percent);
        vTaskDelay(pdMS_TO_TICKS(3000));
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
    if (_mcu_md5_initialized) {
        mbedtls_md5_free(&_mcu_md5_ctx);
        _mcu_md5_initialized = false;
    }

    free(_url);
    _url = NULL;
    _ota_thread = NULL;
    vTaskDelete(NULL);
}

esp_err_t ota_restore_running_boot(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (!running) return ESP_ERR_NOT_FOUND;
    esp_err_t err = esp_ota_set_boot_partition(running);
    if (err != ESP_OK) return err;
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    return (boot && boot->address == running->address) ? ESP_OK : ESP_FAIL;
}

void ota_us673_report_result(bool success)
{
    if (_ota_cb) {
        _ota_cb(_usr_data, success ? OTA_STATE_SUCCESS : OTA_STATE_FAIL,
                success ? 0 : OTA_STATE_RESULT_UPDATE_FAILED, 100);
    }
}

// OTA 是否进行中(下载/写flash阶段)。注意: 仅覆盖 ESP32 下载阶段——US673 UART OTA 是异步 task,
// 那阶段本函数已返回 false, 需配合 us673_ota_is_running() 才能覆盖整个组合 OTA 生命周期(见 cloud.c OTA 入口)。
bool ota_is_running(void)
{
    return _ota_thread != NULL;
}

void ota_start(const char *url, ota_cb_t cb, char *md5, void *usr_data)
{
    if (_ota_thread)
        return;

    assert(_url == NULL);
    // 下载域名由云端下发, 失败时需要它才能判断是哪台主机/哪条链出问题。
    joyinside_log_info("ota start, url = %s", url ? url : "NULL");
    _url = url?strdup(url):NULL;

    if (md5 && strlen(md5) == 32) {
        _expected_md5 = strdup(md5);
    } else {
        _expected_md5 = NULL;
        if (md5) {
            joyinside_log_warn("Invalid MD5 format, skipping verification");
        }
    }

    _err = 0;
    _img_size = 0;
    _download_size = 0;
    _md5_initialized = false;
    _ota_cb = cb;
    _usr_data = usr_data;
    TaskHandle_t handle;
    xTaskCreatePinnedToCoreWithCaps(ota_thread, "ota", 4 * 1024, NULL, 4, &handle, tskNO_AFFINITY, MALLOC_CAP_INTERNAL);
    _ota_thread = (void *)handle;
}