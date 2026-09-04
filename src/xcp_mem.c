#include <stdlib.h>
#include <string.h>

#include "xcp_mem.h"

static xcp_mem_malloc_fn_t s_malloc_fn = NULL;
static xcp_mem_free_fn_t   s_free_fn = NULL;

int xcp_mem_register(xcp_mem_malloc_fn_t malloc_fn, xcp_mem_free_fn_t free_fn)
{
    if ((malloc_fn == NULL) || (free_fn == NULL) || (s_malloc_fn != NULL) || (s_free_fn != NULL)) {
        return -1;
    }

    s_malloc_fn = malloc_fn;
    s_free_fn = free_fn;
    return 0;
}

void *xcp_mem_malloc(size_t size)
{
    return s_malloc_fn ? s_malloc_fn(size) : malloc(size);
}

void *xcp_mem_calloc(size_t nmemb, size_t size)
{
    if (nmemb == 0 || size == 0) {
        return NULL;
    }

    size_t total = nmemb * size;
    if (total / size != nmemb) {
        return NULL;
    }

    void *ptr = xcp_mem_malloc(total);
    if (ptr) {
        memset(ptr, 0, total);
    }
    return ptr;
}

void *xcp_mem_realloc(void *ptr, size_t size)
{
    return xcp_mem_realloc_copy(ptr, 0, size);
}

void *xcp_mem_realloc_copy(void *ptr, size_t old_size, size_t new_size)
{
    if (s_malloc_fn == NULL) {
        (void)old_size;
        return realloc(ptr, new_size);
    }
    if (new_size == 0) {
        xcp_mem_free(ptr);
        return NULL;
    }

    void *new_ptr = s_malloc_fn(new_size);
    if (new_ptr == NULL) {
        return NULL;
    }
    if (ptr != NULL) {
        if (old_size > 0) {
            memcpy(new_ptr, ptr, old_size < new_size ? old_size : new_size);
        }
        s_free_fn(ptr);
    }
    return new_ptr;
}

char *xcp_mem_strdup(const char *str)
{
    if (str == NULL) {
        return NULL;
    }

    size_t length = strlen(str) + 1;
    char *copy = (char *)xcp_mem_malloc(length);
    if (copy) {
        memcpy(copy, str, length);
    }
    return copy;
}

void xcp_mem_free(void *ptr)
{
    if (s_free_fn) {
        s_free_fn(ptr);
    } else {
        free(ptr);
    }
}
