/*
 * app_mem.h — tiered allocation policy (the project memory standard).
 *
 * One entry point per tier (internal/psram/dma) states intent at the call
 * site; free is tier-agnostic.
 *
 * DISCIPLINE: an object and its buffers live in ONE tier; every heap-owning
 * struct has exactly one *_destroy() (alloc/free symmetric); large resident
 * buffers are registered via app_mem_pool_register() for auditability.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "joyinside_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Allocate from internal RAM (small control structs)
 *
 * @return  Block pointer, or NULL on failure
 */
void *app_mem_alloc(size_t size);

/**
 * @brief  Zero-initialised internal-RAM allocation
 */
void *app_mem_calloc(size_t n, size_t size);

/**
 * @brief  Allocate from PSRAM (large/bulk/transient buffers, JSON, payloads)
 */
void *app_mem_alloc_psram(size_t size);

/**
 * @brief  Zero-initialised PSRAM allocation
 */
void *app_mem_calloc_psram(size_t n, size_t size);

/**
 * @brief  Allocate a DMA-capable internal-RAM buffer (for peripheral DMA)
 */
void *app_mem_alloc_dma(size_t size);

/**
 * @brief  Duplicate a string into internal RAM (NULL-safe)
 *
 * @return  New NUL-terminated copy, or NULL on OOM/NULL input
 */
char *app_mem_strdup(const char *s);

/**
 * @brief  Duplicate a string into PSRAM (NULL-safe)
 *
 * @return  New NUL-terminated copy, or NULL on OOM/NULL input
 */
char *app_mem_strdup_psram(const char *s);

/**
 * @brief  Free a block from any tier (NULL-safe)
 */
void app_mem_free(void *ptr);

/**
 * @brief  Register a long-lived resident buffer for auditing (metadata only)
 *
 * @return  ESP_OK, ESP_ERR_INVALID_ARG, or JOYINSIDE_ERR_REGISTRY_FULL
 */
esp_err_t app_mem_pool_register(const char *name, void *ptr, size_t size);

/**
 * @brief  Log heap free/largest per tier plus registered residents
 */
void app_mem_dump(const char *tag);

#ifdef __cplusplus
}
#endif
