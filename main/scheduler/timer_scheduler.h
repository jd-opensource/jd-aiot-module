/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __TIMER_SCHEDULER_H__
#define __TIMER_SCHEDULER_H__

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#define MAX_TIMER_TASK_COUNT        25
#define TIMER_MAX_TASK_NAME_LEN     32
#define TIMER1_PIID                 10

typedef enum {
    TIMER_TYPE_PERIODIC = 0,
    TIMER_TYPE_DELAY,
    TIMER_TYPE_WEEKLY,
    TIMER_TYPE_MONTHLY,
    TIMER_TYPE_ONESHOT,
    TIMER_TYPE_COUNT
} timer_type_t;

typedef void (*timer_scheduler_callback)(void *user_data);

typedef struct {
    uint32_t id;
    char name[TIMER_MAX_TASK_NAME_LEN];
    timer_scheduler_callback callback;
    void *user_data;
    bool enable;
} timer_task_t;

typedef struct {
    uint8_t type;
    union {
        struct {
            uint32_t timestamp;
        } oneshot;
    } config;
} timer_scheduler_t;

typedef struct timer_task_node {
    timer_task_t task;
    timer_scheduler_t scheduler;
    uint32_t last_executed;         // 上次执行时间
    uint32_t next_execution;        // 下次执行时间
    uint16_t execution_count;       // 执行次数统计
    struct timer_task_node *prev;
    struct timer_task_node *next;
} timer_task_node_t;

void timer_scheduler_task(void *arg);

timer_task_t *create_oneshot_task_delay(const char *name, uint32_t delay_seconds, timer_scheduler_callback timer_cb, void *user_data);

timer_task_t *create_oneshot_task_timestamp(const char *name, uint32_t timestamp, timer_scheduler_callback timer_cb, void *user_data);

int delete_oneshot_task(uint32_t id);

esp_err_t timer_manager_init(void);



/**
 * @brief 使用evloop模式初始化定时器管理器
 *
 * @return esp_err_t ESP_OK表示成功，ESP_FAIL表示失败
 */
esp_err_t timer_manager_init_evloop(void);

/**
 * @brief 停止evloop模式的定时器管理器
 *
 * @return esp_err_t ESP_OK表示成功
 */
esp_err_t timer_manager_stop_evloop(void);

#endif