#include "ring_buf.h"
#include <stdlib.h>
#include "hal_log.h"


void *ring_buffer_init(size_t data_num)
{
    ring_buffer_t *rb = calloc(1, sizeof(ring_buffer_t));
    if (!rb) {
        hal_log_err("Failed to allocate memory for ring buffer");
        return NULL;
    }
    rb->data_num = data_num;
    rb->data = (data_t *)calloc(data_num, sizeof(data_t));
    if (!rb->data) {
        hal_log_err("Failed to allocate memory for data array");
        free(rb);
        return NULL;
    }

    for (int i = 0; i < data_num; i++) {
        rb->data[i].buf = NULL;
        rb->data[i].buf_size = 0;
    }

    rb->head = 0;
    rb->tail = 0;
    rb->is_full = false;
    rb->mutex = xSemaphoreCreateMutex();
    if (!rb->mutex) {
        hal_log_err("Failed to create mutex");
        free(rb->data);
        free(rb);
        return NULL;
    }

    hal_log_info("Ring buffer initialized successfully");
    return rb;
}

void ring_buffer_free(ring_buffer_t *rb)
{
    if (!rb) {
        return;
    }

    if (rb->data) {
        for (int i = 0; i < rb->data_num; i++) {
            if (rb->data[i].buf) {
                free(rb->data[i].buf);
            }
        }
        free(rb->data);
    }

    if (rb->mutex) {
        vSemaphoreDelete(rb->mutex);
    }
    free(rb);
    hal_log_info("Ring buffer freed successfully");
}

bool ring_buffer_write(ring_buffer_t *rb, const uint8_t *data, size_t data_size)
{
    if (!rb) {
        hal_log_err("Ring buffer pointer is NULL");
        return false;
    }
    if (!data) {
        hal_log_err("Data pointer is NULL");
        return false;
    }
    if (!rb->data) {
        hal_log_err("Ring buffer not initialized");
        return false;
    }

    if (xSemaphoreTake(rb->mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (rb->is_full) {
            if (rb->data[rb->head].buf) {
                hal_log_err("Ring buffer is full, cannot write");
                free(rb->data[rb->head].buf);
                rb->data[rb->head].buf = NULL;
                rb->data[rb->head].buf_size = 0;
            }
            rb->tail = (rb->tail + 1) % rb->data_num;
        }

        rb->data[rb->head].buf = (uint8_t *)malloc(data_size);
        if (!rb->data[rb->head].buf) {
            hal_log_err("Failed to allocate memory for data buffer");
            xSemaphoreGive(rb->mutex);
            return false;
        }
        
        memcpy(rb->data[rb->head].buf, data, data_size);
        rb->data[rb->head].buf_size = data_size;
        rb->head = (rb->head + 1) % rb->data_num;
        if (!rb->is_full && rb->head == rb->tail) {
            rb->is_full = true;
        }

        xSemaphoreGive(rb->mutex);
        hal_log_debug("Data written to ring buffer, head: %d, allocated %d bytes", rb->head, data_size);
        return true;
    }
    hal_log_err("Failed to acquire mutex for ring buffer write");
    return false;
}

int ring_buffer_read(ring_buffer_t *rb, uint8_t *data)
{
    if (!rb || !data) {
        hal_log_err("Ring buffer or data pointer is NULL");
        return -1;
    }
    if (!rb->data) {
        hal_log_err("Ring buffer not initialized");
        return -1;
    }

    if (xSemaphoreTake(rb->mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        bool is_empty = (!rb->is_full && (rb->head == rb->tail));
        if (is_empty) {
            hal_log_debug("Ring buffer is empty, cannot read");
            xSemaphoreGive(rb->mutex);
            return 0;
        }

        if (!rb->data[rb->tail].buf) {
            hal_log_warn("No data at tail position %d", rb->tail);
            xSemaphoreGive(rb->mutex);
            return -1;
        }

        uint16_t data_size = rb->data[rb->tail].buf_size;
        memcpy(data, rb->data[rb->tail].buf, data_size);
        free(rb->data[rb->tail].buf);

        rb->data[rb->tail].buf = NULL;
        rb->data[rb->tail].buf_size = 0;
        rb->tail = (rb->tail + 1) % rb->data_num;
        rb->is_full = false;

        xSemaphoreGive(rb->mutex);
        hal_log_debug("Data read from ring buffer, tail: %d, freed memory", rb->tail);
        return data_size;
    }
    
    hal_log_err("Failed to acquire mutex for ring buffer read");
    return -1;
}

bool ring_buffer_is_empty(ring_buffer_t *rb)
{
    if (!rb) {
        return true;
    }

    bool is_empty = true;
    if (xSemaphoreTake(rb->mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        is_empty = (!rb->is_full && (rb->head == rb->tail));
        xSemaphoreGive(rb->mutex);
    }
    return is_empty;
}

bool ring_buffer_is_full(ring_buffer_t *rb)
{
    if (!rb) {
        return false;
    }

    bool is_full = false;
    if (xSemaphoreTake(rb->mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        is_full = rb->is_full;
        xSemaphoreGive(rb->mutex);
    }
    return is_full;
}

uint16_t ring_buffer_size(ring_buffer_t *rb)
{
    if (!rb) {
        return 0;
    }

    uint16_t size = 0;
    if (xSemaphoreTake(rb->mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (rb->is_full) {
            size = rb->data_num;
        } else if (rb->head >= rb->tail) {
            size = rb->head - rb->tail;
        } else {
            size = rb->data_num - rb->tail + rb->head;
        }

        xSemaphoreGive(rb->mutex);
    }
    
    return size;
}