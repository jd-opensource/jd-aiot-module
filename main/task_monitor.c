/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include "task_monitor.h"
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <esp_timer.h>
#include <esp_log.h>

#include <fcntl.h>
#include <sys/socket.h>
#include <lwip/sockets.h>

#include "freertos/idf_additions.h"

#include "esp_gmf_oal_sys.h"

static const char *SOCK_TAG = "sock_monitor";

esp_err_t get_tasks_info(task_info_t *info_array, size_t *num_tasks)
{
    if (info_array == NULL || num_tasks == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

#if !(defined(CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS) && CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS)
    return ESP_ERR_NOT_SUPPORTED;  // 未启用运行时统计
#endif
#if !(defined(CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID) && CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID)
    return ESP_ERR_NOT_SUPPORTED;  // 未启用核心 ID
#endif

    UBaseType_t task_count = uxTaskGetNumberOfTasks();
    if (task_count == 0) {
        return ESP_FAIL;
    }

    // 分配临时状态数组
    TaskStatus_t *status_array = malloc(task_count * sizeof(TaskStatus_t));
    if (status_array == NULL) {
        return ESP_ERR_NO_MEM;
    }

    uint32_t total_run_time = 0;
    task_count = uxTaskGetSystemState(status_array, task_count, &total_run_time);

    // 系统运行时间（微秒）
    int64_t system_time_us = esp_timer_get_time();

    size_t output_num = 0;
    for (UBaseType_t i = 0; i < task_count && output_num < *num_tasks; i++) {
        TaskStatus_t *ts = &status_array[i];
        task_info_t *ti = &info_array[output_num];

        // 复制任务名（保证字符串结束）
        strncpy(ti->name, ts->pcTaskName, TASK_NAME_LEN - 1);
        ti->name[TASK_NAME_LEN - 1] = '\0';

        ti->core_id = ts->xCoreID;          // 核心 ID（0/1 或 tskNO_AFFINITY）
        ti->priority = ts->uxCurrentPriority;

        // 堆栈信息（需要任务句柄）
        TaskHandle_t handle = ts->xHandle;
        if (handle != NULL) {
            ti->stack_total = 8*1024;   // 字节
            UBaseType_t high_water_mark_words = uxTaskGetStackHighWaterMark(handle);
            ti->stack_watermark = high_water_mark_words * sizeof(StackType_t); // 字节
            ti->stack_used = ( ti->stack_watermark > ti->stack_total ? ti->stack_watermark: ti->stack_total - ti->stack_watermark);
        } else {
            ti->stack_total = 0;
            ti->stack_used = 0;
            ti->stack_watermark = 0;
        }

        // CPU 使用率 = 任务运行时间 / 系统运行时间 * 100%
        if (system_time_us > 0) {
            ti->cpu_usage = (ts->ulRunTimeCounter * 100.0f) / system_time_us;
        } else {
            ti->cpu_usage = 0.0f;
        }

        output_num++;
    }

    free(status_array);
    *num_tasks = output_num;

    // 如果实际任务数超过数组容量，返回特殊错误码
    if (task_count > *num_tasks) {
        return ESP_ERR_INVALID_SIZE;
    }

    return ESP_OK;
}

void print_tasks_info(void)
{
    #if 0
    // 先获取任务总数
    UBaseType_t task_count = uxTaskGetNumberOfTasks();
    if (task_count == 0) {
        printf("No tasks found.\n");
        return;
    }

    // 分配足够大的数组
    task_info_t *info = malloc(task_count * sizeof(task_info_t));
    if (info == NULL) {
        printf("Failed to allocate memory for task info.\n");
        return;
    }

    size_t num = task_count;
    esp_err_t ret = get_tasks_info(info, &num);
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_SIZE) {
        printf("Failed to get task info: %s\n", esp_err_to_name(ret));
        free(info);
        return;
    }

    // 打印表头
    printf("\n");
    printf("%-16s %-4s %-4s %-8s %-8s %-8s %-6s\n",
           "Task Name", "Core", "Prio", "Total", "Used", "Watermark", "CPU%%");
    printf("------------------------------------------------------------\n");

    for (size_t i = 0; i < num; i++) {
        task_info_t *ti = &info[i];
        printf("%-16s %-4d %-4lu %-8u %-8u %-8u %5.1f%%\n",
               ti->name,
               ti->core_id>2?2:ti->core_id,
               ti->priority,
               (unsigned int)ti->stack_total,
               (unsigned int)ti->stack_used,
               (unsigned int)ti->stack_watermark,
               ti->cpu_usage);
    }

    free(info);
    #else
    //printf(">>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>\n");
    esp_gmf_oal_sys_get_real_time_stats(3000, false);
    #endif
}

void print_socket_info(void)
{
    /* LWIP 的 socket fd 从 LWIP_SOCKET_OFFSET 开始，共 CONFIG_LWIP_MAX_SOCKETS 个。
     * 遍历这段区间，用 getsockopt(SO_TYPE) 判断该 fd 是否为一个有效 socket。 */
    const int start_fd = LWIP_SOCKET_OFFSET;
    const int max_num  = CONFIG_LWIP_MAX_SOCKETS;

    int used = 0;
    int tcp_cnt = 0;
    int udp_cnt = 0;
    int other_cnt = 0;
    char used_list[max_num * 4 + 1];   /* 记录已用 socket 的相对索引，便于观察泄漏 */
    int list_len = 0;
    used_list[0] = '\0';

    for (int i = 0; i < max_num; i++) {
        int fd = start_fd + i;
        int type = 0;
        socklen_t optlen = sizeof(type);
        /* 有效 socket 才能成功获取 SO_TYPE，否则返回 -1(errno=EBADF/ENOTSOCK) */
        if (lwip_getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &optlen) == 0) {
            used++;
            if (type == SOCK_STREAM) {
                tcp_cnt++;
            } else if (type == SOCK_DGRAM) {
                udp_cnt++;
            } else {
                other_cnt++;
            }
            list_len += snprintf(used_list + list_len,
                                 sizeof(used_list) - list_len,
                                 "%d ", fd);
            if (list_len >= (int)sizeof(used_list) - 1) {
                break;
            }
        }
    }

    ESP_LOGI(SOCK_TAG,
             "lwip sockets: used=%d/%d (tcp=%d udp=%d other=%d), used_fds=[%s]",
             used, max_num, tcp_cnt, udp_cnt, other_cnt, used_list);
}