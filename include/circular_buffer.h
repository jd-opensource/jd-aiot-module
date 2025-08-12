/**
 * @file circular_buffer.h
 * @brief 线程安全的循环缓冲区实现
 */

#ifndef CIRCULAR_BUFFER_H
#define CIRCULAR_BUFFER_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

/**
 * @brief 循环缓冲区结构体
 */
typedef struct {
    uint8_t *buffer;           ///< 缓冲区数据指针
    size_t size;              ///< 缓冲区总大小
    volatile size_t read;     ///< 读指针位置
    volatile size_t write;    ///< 写指针位置
    SemaphoreHandle_t mutex;  ///< 互斥锁
    bool is_full;             ///< 缓冲区是否已满
} circular_buffer_t;

/**
 * @brief 初始化循环缓冲区
 * @param cb 循环缓冲区指针
 * @param size 缓冲区大小
 * @return 成功返回 true，失败返回 false
 */
bool circular_buffer_init(circular_buffer_t *cb, size_t size);

/**
 * @brief 销毁循环缓冲区
 * @param cb 循环缓冲区指针
 */
void circular_buffer_destroy(circular_buffer_t *cb);

/**
 * @brief 写入数据到循环缓冲区
 * @param cb 循环缓冲区指针
 * @param data 要写入的数据
 * @param len 要写入的数据长度
 * @return 实际写入的字节数
 */
size_t circular_buffer_write(circular_buffer_t *cb, const uint8_t *data, size_t len);

/**
 * @brief 从循环缓冲区读取数据
 * @param cb 循环缓冲区指针
 * @param data 读取数据的目标缓冲区
 * @param len 要读取的数据长度
 * @return 实际读取的字节数
 */
size_t circular_buffer_read(circular_buffer_t *cb, uint8_t *data, size_t len);

/**
 * @brief 获取循环缓冲区中可用的数据量
 * @param cb 循环缓冲区指针
 * @return 可读取的字节数
 */
size_t circular_buffer_available(const circular_buffer_t *cb);

/**
 * @brief 获取循环缓冲区中的剩余空间
 * @param cb 循环缓冲区指针
 * @return 可写入的字节数
 */
size_t circular_buffer_free_space(const circular_buffer_t *cb);

/**
 * @brief 检查循环缓冲区是否为空
 * @param cb 循环缓冲区指针
 * @return 为空返回 true，否则返回 false
 */
bool circular_buffer_is_empty(const circular_buffer_t *cb);

/**
 * @brief 检查循环缓冲区是否已满
 * @param cb 循环缓冲区指针
 * @return 已满返回 true，否则返回 false
 */
bool circular_buffer_is_full(const circular_buffer_t *cb);

/**
 * @brief 清空循环缓冲区
 * @param cb 循环缓冲区指针
 */
void circular_buffer_clear(circular_buffer_t *cb);

#endif /* CIRCULAR_BUFFER_H */