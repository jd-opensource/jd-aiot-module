#ifndef __XCP_MEM_H__
#define __XCP_MEM_H__

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Allocate a block of memory
 *
 * @param[in]  size  Block size in bytes
 *
 * @return
 *       - Non-NULL  Pointer to the allocated block
 *       - NULL      On failure
 */
typedef void *(*xcp_mem_malloc_fn_t)(size_t size);

/**
 * @brief  Free a block allocated by xcp_mem_malloc_fn_t
 *
 * @param[in]  ptr  Pointer returned by the allocator, may be NULL
 */
typedef void (*xcp_mem_free_fn_t)(void *ptr);

/**
 * @brief  Register custom memory allocators
 *
 *         All allocations and frees inside the xcp_client library are routed
 *         through the registered allocators. Call this before creating any
 *         client, transport, or parsed message; while any library object is
 *         alive the registered allocators must stay valid and must not be
 *         changed by calling this function again.
 *
 * @param[in]  malloc_fn  Custom allocator; when NULL the libc malloc is used
 * @param[in]  free_fn    Custom deallocator matching malloc_fn; when NULL the
 *                        libc free is used
 *
 * @return
 *       - 0   On success
 *       - -1  If only one of the two functions is NULL
 */
int xcp_mem_register(xcp_mem_malloc_fn_t malloc_fn, xcp_mem_free_fn_t free_fn);

/**
 * @brief  Allocate a block through the registered allocator
 *
 * @param[in]  size  Block size in bytes
 *
 * @return
 *       - Non-NULL  Pointer to the allocated block
 *       - NULL      On failure
 */
void *xcp_mem_malloc(size_t size);

/**
 * @brief  Allocate and zero a block through the registered allocator
 *
 * @param[in]  nmemb  Number of elements
 * @param[in]  size   Size of one element in bytes
 *
 * @return
 *       - Non-NULL  Pointer to the zeroed block
 *       - NULL      On failure
 */
void *xcp_mem_calloc(size_t nmemb, size_t size);

/**
 * @brief  Resize a block through the registered allocator
 *
 *         With the libc allocator this is realloc(). With a custom allocator
 *         the old size is unknown, so the old contents are not preserved;
 *         use xcp_mem_realloc_copy() when the contents must survive.
 *
 * @param[in]  ptr   Block previously returned by xcp_mem_malloc() /
 *                   xcp_mem_calloc(), may be NULL
 * @param[in]  size  New block size in bytes
 *
 * @return
 *       - Non-NULL  Pointer to the resized block
 *       - NULL      On failure; with the libc allocator the original block
 *                   stays valid
 */
void *xcp_mem_realloc(void *ptr, size_t size);

/**
 * @brief  Resize a block, preserving the first old_size bytes
 *
 * @param[in]  ptr       Block previously returned by xcp_mem_malloc() /
 *                       xcp_mem_calloc(), may be NULL
 * @param[in]  old_size  Number of bytes at ptr to preserve
 * @param[in]  new_size  New block size in bytes
 *
 * @return
 *       - Non-NULL  Pointer to the resized block
 *       - NULL      On failure; the original block stays valid
 */
void *xcp_mem_realloc_copy(void *ptr, size_t old_size, size_t new_size);

/**
 * @brief  Duplicate a NUL-terminated string
 *
 * @param[in]  str  String to duplicate, may be NULL
 *
 * @return
 *       - Non-NULL  Heap copy of str
 *       - NULL      If str is NULL or allocation fails
 */
char *xcp_mem_strdup(const char *str);

/**
 * @brief  Free a block allocated by the xcp_mem_* functions
 *
 * @param[in]  ptr  Block pointer, may be NULL
 */
void xcp_mem_free(void *ptr);

#ifdef __cplusplus
}
#endif

#endif
