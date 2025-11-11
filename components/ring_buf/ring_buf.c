#include "ring_buf.h"
#include <stdlib.h>
#include "hal_log.h"


void *ring_buffer_init(size_t data_num, int buffer_block_max)
{
    ring_buffer_t *rb = calloc(1, sizeof(ring_buffer_t));
    if (!rb) {
        hal_log_err("Failed to allocate memory for ring buffer");
        return NULL;
    }
    rb->data_num = data_num;
    rb->data_block_max = buffer_block_max;
    rb->data = (data_t *)calloc(data_num, sizeof(data_t));
    if (!rb->data) {
        hal_log_err("Failed to allocate memory for data array");
        free(rb);
        return NULL;
    }
    rb->data_ptr = (void *)calloc(data_num, buffer_block_max);
    if (!rb->data_ptr) {
        hal_log_err("Failed to allocate memory for data ptr array");
        free(rb->data);
        free(rb);
        return NULL;
    }

    for (int i = 0; i < data_num; i++) {
        rb->data[i].buf = rb->data_ptr + (i * buffer_block_max);
        rb->data[i].buf_size = 0;
    }

    rb->head = 0;
    rb->tail = 0;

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

    if (rb->data_ptr) {
        free(rb->data_ptr);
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
        
        data_size = (data_size > rb->data_block_max) ? (rb->data_block_max):(data_size);

        memcpy(rb->data[rb->tail].buf, data, data_size);
        rb->data[rb->tail].buf_size = data_size;
        rb->tail = (rb->tail + 1) % rb->data_num;
        if ( rb->tail == rb->head ) {
            rb->head = (rb->head + 1) % rb->data_num;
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

        if (rb->data[rb->head].buf_size == 0) {
            // hal_log_debug("Ring buffer is empty, cannot read");
            xSemaphoreGive(rb->mutex);
            return 0;
        }
        
        uint16_t data_size = ( rb->data[rb->head].buf_size > rb->data_block_max ) ? (rb->data_block_max) : (rb->data[rb->head].buf_size);
        memcpy(data, rb->data[rb->head].buf, data_size);
        rb->data[rb->head].buf_size = 0;
        rb->head = (rb->head + 1) % rb->data_num;
       
        xSemaphoreGive(rb->mutex);
        hal_log_debug("Data read from ring buffer, tail: %d, freed memory", rb->tail);
        return data_size;
    }
    
    hal_log_err("Failed to acquire mutex for ring buffer read");
    return -1;
}


