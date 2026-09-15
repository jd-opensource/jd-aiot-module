/*
 * app_mem.h — 分层内存分配策略（项目内存规范）。
 *
 * 每个层级（internal/psram/dma）使用独立入口，使调用处明确表达意图；
 * 释放操作不区分层级。
 *
 * 约束：对象及其缓冲区位于同一层级；每个持有堆内存的结构体仅有一个
 * *_destroy()（分配与释放对称）；大型常驻缓冲区通过
 * app_mem_pool_register() 登记，便于审计。
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "joyinside_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 从内部 RAM 分配内存，用于小型控制结构
 *
 * @param[in] size 待分配字节数
 * @return 内存块指针；失败时返回 NULL
 */
void *app_mem_alloc(size_t size);

/**
 * @brief 从内部 RAM 分配并清零内存
 *
 * @param[in] n 元素数量
 * @param[in] size 单个元素字节数
 * @return 已清零内存块指针；失败时返回 NULL
 */
void *app_mem_calloc(size_t n, size_t size);

/**
 * @brief 从 PSRAM 分配内存，用于大型、批量或临时缓冲区、JSON 和负载
 *
 * @param[in] size 待分配字节数
 * @return 内存块指针；失败时返回 NULL
 */
void *app_mem_alloc_psram(size_t size);

/**
 * @brief 从 PSRAM 分配并清零内存
 *
 * @param[in] n 元素数量
 * @param[in] size 单个元素字节数
 * @return 已清零内存块指针；失败时返回 NULL
 */
void *app_mem_calloc_psram(size_t n, size_t size);

/**
 * @brief 从内部 RAM 分配可供外设 DMA 使用的缓冲区
 *
 * @param[in] size 待分配字节数
 * @return DMA 内存块指针；失败时返回 NULL
 */
void *app_mem_alloc_dma(size_t size);

/**
 * @brief 将字符串复制到内部 RAM，可安全传入 NULL
 *
 * @param[in] s 待复制的 NUL 结尾字符串
 * @return 新的 NUL 结尾副本；内存不足或输入为 NULL 时返回 NULL
 */
char *app_mem_strdup(const char *s);

/**
 * @brief 将字符串复制到 PSRAM，可安全传入 NULL
 *
 * @param[in] s 待复制的 NUL 结尾字符串
 * @return 新的 NUL 结尾副本；内存不足或输入为 NULL 时返回 NULL
 */
char *app_mem_strdup_psram(const char *s);

/**
 * @brief 释放任意层级的内存，可安全传入 NULL
 *
 * @param[in] ptr 待释放内存块
 * @return 无返回值
 */
void app_mem_free(void *ptr);

/**
 * @brief 登记长生命周期常驻缓冲区以供审计，仅记录元数据
 *
 * @param[in] name 常驻内存名称，字符串不被复制
 * @param[in] ptr 常驻内存块地址
 * @param[in] size 常驻内存块字节数
 * @return ESP_OK、ESP_ERR_INVALID_ARG 或 JOYINSIDE_ERR_REGISTRY_FULL
 */
esp_err_t app_mem_pool_register(const char *name, void *ptr, size_t size);

/**
 * @brief 输出各层堆的空闲量、最大块及已登记常驻内存
 *
 * @param[in] tag 本次审计标签；可为 NULL
 * @return 无返回值
 */
void app_mem_dump(const char *tag);

#ifdef __cplusplus
}
#endif
