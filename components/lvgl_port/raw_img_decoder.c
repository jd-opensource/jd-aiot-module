/**
 * raw_img_decoder.c — 见 .h 头注释。照 lv_bin_decoder 的 decode_rgb 路径实现,
 * 区别只有两点:info 写死头(不读文件)、像素从文件偏移 0 读(RAW 无 12 字节头)。
 */
#include "raw_img_decoder.h"

#include "lvgl.h"
#include "draw/lv_image_decoder_private.h"   // lv_image_decoder_dsc_t / lv_image_cache_data_t 完整定义(公开头只前置声明)
#include "esp_log.h"

static const char *TAG = "rawimg";

/* 固定格式:整屏 466x466 RGB565(和面板一致) */
#define RAW_IMG_W       466
#define RAW_IMG_H       466
#define RAW_IMG_CF      LV_COLOR_FORMAT_RGB565
#define RAW_IMG_STRIDE  (RAW_IMG_W * 2)                 /* 932 */
#define RAW_IMG_SIZE    (RAW_IMG_STRIDE * RAW_IMG_H)    /* 434312 */

/* 只处理无头 RAW 的 .bin 文件源(SquareLine "Binary raw" 导出)。
 * 本解码器在 lv_init() 后注册 → 位于解码器链表头 → 先于 LVGL 内置 bin 解码器被问到,
 * 故内置的(会去读 12 字节文件头,对无头图会读错)永远轮不到。
 * 其余源(变量图/符号)一律不接,交给别的解码器。 */
static bool is_raw_src(lv_image_decoder_dsc_t *dsc)
{
    return dsc->src_type == LV_IMAGE_SRC_FILE
           && lv_strcmp(lv_fs_get_ext(dsc->src), "bin") == 0;
}

/* info:把头写死,不读文件(RAW 本就没头) */
static lv_result_t raw_info_cb(lv_image_decoder_t *decoder,
                               lv_image_decoder_dsc_t *dsc, lv_image_header_t *header)
{
    LV_UNUSED(decoder);
    if (!is_raw_src(dsc)) return LV_RESULT_INVALID;

    lv_memzero(header, sizeof(*header));
    header->magic  = LV_IMAGE_HEADER_MAGIC;
    header->cf     = RAW_IMG_CF;
    header->w      = RAW_IMG_W;
    header->h      = RAW_IMG_H;
    header->stride = RAW_IMG_STRIDE;
    return LV_RESULT_OK;
}

/* open:按需把整帧像素从偏移 0 读进 draw_buf(→PSRAM),再交给 image cache 托管 */
static lv_result_t raw_open_cb(lv_image_decoder_t *decoder, lv_image_decoder_dsc_t *dsc)
{
    if (!is_raw_src(dsc)) return LV_RESULT_INVALID;

    lv_fs_file_t f;
    if (lv_fs_open(&f, dsc->src, LV_FS_MODE_RD) != LV_FS_RES_OK) {
        ESP_LOGW(TAG, "open failed: %s", (const char *)dsc->src);
        return LV_RESULT_INVALID;
    }

    lv_draw_buf_t *decoded = lv_draw_buf_create(RAW_IMG_W, RAW_IMG_H, RAW_IMG_CF, RAW_IMG_STRIDE);
    if (!decoded) {
        lv_fs_close(&f);
        ESP_LOGE(TAG, "draw_buf alloc failed (%d bytes)", RAW_IMG_SIZE);
        return LV_RESULT_INVALID;
    }

    uint32_t rn = 0;
    lv_fs_res_t res = lv_fs_read(&f, decoded->data, RAW_IMG_SIZE, &rn);   /* 从偏移 0 起读 */
    lv_fs_close(&f);
    if (res != LV_FS_RES_OK || rn != RAW_IMG_SIZE) {
        ESP_LOGW(TAG, "read failed: res=%d rn=%u/%d", res, (unsigned)rn, RAW_IMG_SIZE);
        lv_draw_buf_destroy(decoded);
        return LV_RESULT_INVALID;
    }

    dsc->decoded = decoded;

    /* 缓存未开:交给 close_cb 释放(用 user_data 记住这块 buf) */
    if (!lv_image_cache_is_enabled()) {
        dsc->user_data = decoded;
        return LV_RESULT_OK;
    }

    /* 缓存已开:加入 image cache,之后由 cache 的 LRU 淘汰负责销毁 draw_buf */
    lv_image_cache_data_t search_key;
    search_key.src_type   = dsc->src_type;
    search_key.src        = dsc->src;
    search_key.slot.size  = decoded->data_size;

    lv_cache_entry_t *entry = lv_image_decoder_add_to_cache(decoder, &search_key, decoded, NULL);
    if (entry == NULL) {
        lv_draw_buf_destroy(decoded);
        return LV_RESULT_INVALID;
    }
    dsc->cache_entry = entry;   /* 由 lv_image_decoder_close 释放引用 */
    return LV_RESULT_OK;
}

static void raw_close_cb(lv_image_decoder_t *decoder, lv_image_decoder_dsc_t *dsc)
{
    LV_UNUSED(decoder);
    /* 缓存开时 buf 归 cache 所有(core 释放 cache_entry),这里不动;
     * 缓存关时我们自己建的 buf 要自己销毁。 */
    if (!lv_image_cache_is_enabled() && dsc->user_data) {
        lv_draw_buf_destroy((lv_draw_buf_t *)dsc->user_data);
        dsc->user_data = NULL;
    }
}

/* 在 lv_init() 之后调用一次:注册 .bin(无头 RAW RGB565)解码器。 */
void raw_img_decoder_init(void)
{
    lv_image_decoder_t *dec = lv_image_decoder_create();
    if (dec == NULL) {
        ESP_LOGE(TAG, "decoder create failed");
        return;
    }
    lv_image_decoder_set_info_cb(dec, raw_info_cb);
    lv_image_decoder_set_open_cb(dec, raw_open_cb);
    lv_image_decoder_set_close_cb(dec, raw_close_cb);
    ESP_LOGI(TAG, "raw RGB565 %dx%d decoder registered", RAW_IMG_W, RAW_IMG_H);
}
