/*
 * app_mem.h — memory allocation policy (the project memory standard).
 *
 * One allocation entry point per memory tier, so every allocation states its
 * intent at the call site. Free is tier-agnostic. See DISCIPLINE below.
 *
 * DISCIPLINE
 *   - An object and every buffer/string it owns live in ONE tier.
 *   - Every struct that owns heap gets exactly one *_destroy(); alloc/free
 *     are symmetric — never express "not freed here" with a comment only.
 *   - Tier choice:
 *       internal  small control structs, anything touched by ISR/DMA-adjacent
 *                 code, short-lived scratch, linked-list nodes.
 *       psram     large or bulk buffers (> ~512 B), media, JSON, protocol
 *                 payloads, per-connection buffers.
 *       dma       buffers handed to a peripheral DMA engine (e.g. LCD).
 *   - Large resident buffers (play ring, prompt, WS frame, decode) are
 *     allocated once at init and registered via app_mem_pool_register() so the
 *     resident footprint is auditable and releasable for low-power.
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
 * @brief  Allocate from internal RAM (default tier: small control structs)
 *
 * @param[in]  size  Bytes to allocate
 *
 * @return Pointer to the block, or NULL on failure (caller must log/handle)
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
 * @brief  Duplicate a string into internal RAM
 *
 * @return New NUL-terminated copy, or NULL (on OOM or NULL input)
 */
char *app_mem_strdup(const char *s);

/**
 * @brief  Duplicate a string into PSRAM
 */
char *app_mem_strdup_psram(const char *s);

/**
 * @brief  Free a block from any tier
 *
 * @note   Safe on NULL. Works regardless of which app_mem_alloc* produced it.
 *
 * @param[in]  ptr  Block to free, or NULL
 */
void app_mem_free(void *ptr);

/**
 * @brief  Register a long-lived resident buffer for auditing
 *
 * @note   Records metadata only; does not take ownership. Intended for the few
 *         large buffers that live for the process lifetime.
 *
 * @param[in]  name  Stable label (not copied; use a string literal)
 * @param[in]  ptr   The resident buffer
 * @param[in]  size  Its size in bytes
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  If name or ptr is NULL
 *       - JOYINSIDE_ERR_REGISTRY_FULL If the resident table is full
 */
esp_err_t app_mem_pool_register(const char *name, void *ptr, size_t size);

/**
 * @brief  Log current heap free/largest per tier plus registered residents
 *
 * @param[in]  tag  Short context label included in the log line
 */
void app_mem_dump(const char *tag);

#ifdef __cplusplus
}
#endif
