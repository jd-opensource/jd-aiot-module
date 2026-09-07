#include "app_mem.h"
#include "joyinside_err.h"

#include <string.h>

#include "joyinside_log.h"
#include "esp_heap_caps.h"

#define APP_MEM_POOL_MAX  8

typedef struct {
    const char *name;
    void       *ptr;
    size_t      size;
} app_mem_resident_t;

static const char *TAG = "app_mem";
static app_mem_resident_t s_residents[APP_MEM_POOL_MAX];
static size_t s_resident_count;

/* 从内部 RAM 分配内存。 */
void *app_mem_alloc(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

/* 从内部 RAM 分配并清零内存。 */
void *app_mem_calloc(size_t n, size_t size)
{
    return heap_caps_calloc(n, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

/* 从 PSRAM 分配内存。 */
void *app_mem_alloc_psram(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

/* 从 PSRAM 分配并清零内存。 */
void *app_mem_calloc_psram(size_t n, size_t size)
{
    return heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

/* 从内部 RAM 分配 DMA 内存。 */
void *app_mem_alloc_dma(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
}

/* 将字符串复制到内部 RAM。 */
char *app_mem_strdup(const char *s)
{
    if (s == NULL) {
        return NULL;
    }
    size_t len = strlen(s) + 1;
    char *out = (char *)app_mem_alloc(len);
    if (out == NULL) {
        joyinside_log_err(TAG, "Strdup failed: OOM for %u bytes (internal)", (unsigned)len);
        return NULL;
    }
    memcpy(out, s, len);
    return out;
}

/* 将字符串复制到 PSRAM。 */
char *app_mem_strdup_psram(const char *s)
{
    if (s == NULL) {
        return NULL;
    }
    size_t len = strlen(s) + 1;
    char *out = (char *)app_mem_alloc_psram(len);
    if (out == NULL) {
        joyinside_log_err(TAG, "Strdup failed: OOM for %u bytes (psram)", (unsigned)len);
        return NULL;
    }
    memcpy(out, s, len);
    return out;
}

/* 释放任意层级的内存。 */
void app_mem_free(void *ptr)
{
    heap_caps_free(ptr);
}

/* 登记常驻内存以供审计。 */
esp_err_t app_mem_pool_register(const char *name, void *ptr, size_t size)
{
    if (name == NULL || ptr == NULL) {
        joyinside_log_err(TAG, "Register failed: name or ptr is NULL");
        return ESP_ERR_INVALID_ARG;
    }
    if (s_resident_count >= APP_MEM_POOL_MAX) {
        joyinside_log_err(TAG, "Register '%s': resident table full (%d)", name, APP_MEM_POOL_MAX);
        return JOYINSIDE_ERR_REGISTRY_FULL;
    }
    s_residents[s_resident_count].name = name;
    s_residents[s_resident_count].ptr = ptr;
    s_residents[s_resident_count].size = size;
    s_resident_count++;
    joyinside_log_info(TAG, "Register '%s': %u bytes resident", name, (unsigned)size);
    return ESP_OK;
}

/* 输出各层堆与常驻内存状态。 */
void app_mem_dump(const char *tag)
{
    joyinside_log_info(TAG, "[%s] INTERNAL free=%u largest=%u | DMA free=%u | SPIRAM free=%u largest=%u",
             tag ? tag : "",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    for (size_t i = 0; i < s_resident_count; i++) {
        joyinside_log_info(TAG, "  resident '%s': %u bytes", s_residents[i].name, (unsigned)s_residents[i].size);
    }
}
