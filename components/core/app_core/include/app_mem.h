/* 分层内存申请入口：按 internal/psram/dma 三层申请，释放不分层。 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "joyinside_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

void *app_mem_alloc(size_t size);

void *app_mem_calloc(size_t n, size_t size);

void *app_mem_alloc_psram(size_t size);

void *app_mem_calloc_psram(size_t n, size_t size);

void *app_mem_alloc_dma(size_t size);

char *app_mem_strdup(const char *s);

char *app_mem_strdup_psram(const char *s);

void app_mem_free(void *ptr);

esp_err_t app_mem_pool_register(const char *name, void *ptr, size_t size);

void app_mem_dump(const char *tag);

#ifdef __cplusplus
}
#endif
