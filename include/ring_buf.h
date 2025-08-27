#ifndef __RING_BUF_H__
#define __RING_BUF_H__

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

typedef struct {
    uint8_t *buf;
    uint16_t buf_size;
} data_t;

typedef struct {
    data_t *data;
    SemaphoreHandle_t mutex;
    uint16_t head;
    uint16_t tail;
    uint16_t data_num;
    bool is_full;
} ring_buffer_t;

typedef void* ring_buffer_handle_t;

void *ring_buffer_init(size_t data_num);

void ring_buffer_free(ring_buffer_t *rb);

bool ring_buffer_write(ring_buffer_t *rb, const uint8_t *data, size_t data_size);

int ring_buffer_read(ring_buffer_t *rb, uint8_t *data);

bool ring_buffer_is_empty(ring_buffer_t *rb);

bool ring_buffer_is_full(ring_buffer_t *rb);

uint16_t ring_buffer_size(ring_buffer_t *rb);

#endif /* __RING_BUF_H__ */
