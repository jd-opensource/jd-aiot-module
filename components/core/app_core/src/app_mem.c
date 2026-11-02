#include "app_mem.h"
#include "joyinside_err.h"

#include <string.h>

#include "joyinside_log.h"
#include "esp_heap_caps.h"

#define APP_MEM_POOL_MAX                                 8

/* 常驻内存登记项。 */
typedef struct
{
    const char *name;                                    /* 常驻内存名称。 */
    void       *ptr;                                     /* 常驻内存块地址。 */
    size_t      size;                                    /* 常驻内存块字节数。 */
} app_mem_resident_t;

static const char *TAG = "app_mem";                      /* 日志模块标签。 */
static app_mem_resident_t s_residents[APP_MEM_POOL_MAX]; /* 常驻内存登记表。 */
static size_t s_resident_count;                          /* 已登记常驻内存数量。 */

/**
 * @brief 从内部 RAM 分配内存。
 * @param[in] size 待分配字节数。
 * @return 内存块指针；失败时返回 NULL。
 */
void *app_mem_alloc(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

/**
 * @brief 从内部 RAM 分配并清零内存。
 * @param[in] n 元素数量。
 * @param[in] size 单个元素字节数。
 * @return 已清零内存块指针；失败时返回 NULL。
 */
void *app_mem_calloc(size_t n, size_t size)
{
    return heap_caps_calloc(n, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

/**
 * @brief 从 PSRAM 分配内存。
 * @param[in] size 待分配字节数。
 * @return 内存块指针；失败时返回 NULL。
 */
void *app_mem_alloc_psram(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

/**
 * @brief 从 PSRAM 分配并清零内存。
 * @param[in] n 元素数量。
 * @param[in] size 单个元素字节数。
 * @return 已清零内存块指针；失败时返回 NULL。
 */
void *app_mem_calloc_psram(size_t n, size_t size)
{
    return heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

/**
 * @brief 从内部 RAM 分配 DMA 内存。
 * @param[in] size 待分配字节数。
 * @return DMA 内存块指针；失败时返回 NULL。
 */
void *app_mem_alloc_dma(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
}

/**
 * @brief 将字符串复制到内部 RAM。
 * @param[in] s 待复制字符串；可为 NULL。
 * @return 字符串副本；输入为 NULL 或分配失败时返回 NULL。
 */
char *app_mem_strdup(const char *s)
{
    /* 输入为空时没有可复制内容。 */
    if (s == NULL)
    {
        return NULL;
    }

    size_t len = strlen(s) + 1;              /* 含结尾 NUL 的复制字节数。 */
    char *out = (char *)app_mem_alloc(len);  /* 内部 RAM 中的字符串副本。 */

    /* 副本分配失败时记录内存不足。 */
    if (out == NULL)
    {
        joyinside_log_err(TAG, "Strdup failed: OOM for %u bytes (internal)", (unsigned)len);
        return NULL;
    }
    memcpy(out, s, len);
    return out;
}

/**
 * @brief 将字符串复制到 PSRAM。
 * @param[in] s 待复制字符串；可为 NULL。
 * @return 字符串副本；输入为 NULL 或分配失败时返回 NULL。
 */
char *app_mem_strdup_psram(const char *s)
{
    /* 输入为空时没有可复制内容。 */
    if (s == NULL)
    {
        return NULL;
    }

    size_t len = strlen(s) + 1;                    /* 含结尾 NUL 的复制字节数。 */
    char *out = (char *)app_mem_alloc_psram(len);  /* PSRAM 中的字符串副本。 */

    /* 副本分配失败时记录内存不足。 */
    if (out == NULL)
    {
        joyinside_log_err(TAG, "Strdup failed: OOM for %u bytes (psram)", (unsigned)len);
        return NULL;
    }
    memcpy(out, s, len);
    return out;
}

/**
 * @brief 释放任意层级的内存。
 * @param[in] ptr 待释放内存块；可为 NULL。
 * @return 无返回值。
 */
void app_mem_free(void *ptr)
{
    heap_caps_free(ptr);
}

/**
 * @brief 登记常驻内存以供审计。
 * @param[in] name 常驻内存名称。
 * @param[in] ptr 常驻内存块地址。
 * @param[in] size 常驻内存块字节数。
 * @return 成功返回 ESP_OK，否则返回参数或容量错误。
 */
esp_err_t app_mem_pool_register(const char *name, void *ptr, size_t size)
{
    /* 名称或地址无效时拒绝登记。 */
    if (name == NULL || ptr == NULL)
    {
        joyinside_log_err(TAG, "Register failed: name or ptr is NULL");
        return ESP_ERR_INVALID_ARG;
    }

    /* 已登记数量达到表容量时拒绝新增项。 */
    if (s_resident_count >= APP_MEM_POOL_MAX)
    {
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

/**
 * @brief 输出各层堆与常驻内存状态。
 * @param[in] tag 本次审计标签；可为 NULL。
 * @return 无返回值。
 */
void app_mem_dump(const char *tag)
{
    joyinside_log_info(TAG, "[%s] INTERNAL free=%u largest=%u | DMA free=%u | SPIRAM free=%u largest=%u",
                       tag ? tag : "",
                       (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                       (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                       (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
                       (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                       (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));

    /* 逐项输出所有已登记常驻内存。 */
    for (size_t i = 0; i < s_resident_count; i++)
    {
        joyinside_log_info(TAG, "  resident '%s': %u bytes", s_residents[i].name,
                           (unsigned)s_residents[i].size);
    }
}
