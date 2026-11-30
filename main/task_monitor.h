/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef TASK_MONITOR_H
#define TASK_MONITOR_H

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_err.h>

#define TASK_NAME_LEN configMAX_TASK_NAME_LEN

typedef struct {
    char name[TASK_NAME_LEN];
    int core_id;                // 任务运行的核心（-1 表示未固定）
    UBaseType_t priority;
    size_t stack_total;          // 总堆栈（字节）
    size_t stack_used;           // 已使用堆栈（字节）
    size_t stack_watermark;      // 剩余水位（字节）
    float cpu_usage;             // CPU 使用率（%）
} task_info_t;

/**
 * @brief 获取所有任务的状态信息
 * @param info_array 输出：任务信息数组（由调用者分配）
 * @param num_tasks 输入：数组容量；输出：实际任务数
 * @return ESP_OK 成功；ESP_ERR_NOT_SUPPORTED 功能未开启；ESP_ERR_INVALID_SIZE 数组太小；ESP_FAIL 其他错误
 */
esp_err_t get_tasks_info(task_info_t *info_array, size_t *num_tasks);

/**
 * @brief 打印所有任务的详细状态（类似 top 命令）
 */
void print_tasks_info(void);

/**
 * @brief 打印当前 LWIP 已占用的 socket 数量及 fd 列表
 *        用于排查 socket/fd 泄漏（观察 used 是否随时间单调增长）
 */
void print_socket_info(void);

#endif // TASK_MONITOR_H