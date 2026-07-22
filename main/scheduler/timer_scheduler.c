#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "time.h"

#include "joyinside_kv.h"
#include "joyinside_log.h"
#include "timer_scheduler.h"
#include "utlist.h"

#define TIMER_CHECK_INTERVAL_MS         500

typedef struct {
    timer_task_node_t *head;
    uint32_t task_count;
    uint32_t next_task_id;
    bool initialized;
} timer_manager_t;

static timer_manager_t g_timer_manager = {0};
static SemaphoreHandle_t timer_mutex = NULL;

// 待机低功耗: 协作式暂停调度任务(它每 500ms 轮询唤醒 CPU)。不用 vTaskSuspend——回调在持 timer_mutex 时执行, 强挂会死锁。
static TaskHandle_t s_sched_task = NULL;
static volatile bool s_sched_paused = false;

// 全局变量用于evloop定时器
static uint64_t g_timer_scheduler_evloop_timer = 0;
static void *g_evloop_instance = NULL;


static uint32_t calculate_next_execution(const timer_scheduler_t *scheduler, uint32_t current_time)
{
    // struct tm timeinfo;
    // time_t now = current_time;
    // localtime_r(&now, &timeinfo);

    switch (scheduler->type) {
        case TIMER_TYPE_ONESHOT:
            joyinside_log_info("TIMER_TYPE_ONESHOT");
            return scheduler->config.oneshot.timestamp;
        default:
            return 0;
    }
}

int task_compare(timer_task_node_t *a, timer_task_node_t *b)
{
    if (a->next_execution > b->next_execution) {
        return 1;
    } else if (a->next_execution < b->next_execution) {
        return -1;
    } else {
        return (a->task.id > b->task.id) ? 1 : -1;
    }
}

int delete_oneshot_task(uint32_t id)
{
    joyinside_log_debug("Deleting task: (ID: %u)", id);
    xSemaphoreTake(timer_mutex, portMAX_DELAY);
    timer_task_node_t *elt, *tmp;
    
    if (g_timer_manager.head == NULL) {
        joyinside_log_warn("No tasks to delete");
        xSemaphoreGive(timer_mutex);
        return 0;
    }

    DL_FOREACH_SAFE(g_timer_manager.head, elt, tmp) {
        if (elt->task.id == id) {
            joyinside_log_info("Deleting task: %s (ID: %u)", elt->task.name, elt->task.id);
            DL_DELETE(g_timer_manager.head, elt);
            g_timer_manager.task_count--;
            free(elt);
        }
    }

    xSemaphoreGive(timer_mutex);
    return 0;
}

/**
 * @brief timer manager task
 * 
 * @param arg 
 */
void timer_scheduler_task(void *arg)
{
    joyinside_log_info("Timer scheduler task started with sorted list");

    while (1) {
        if (s_sched_paused) {                  // 待机暂停(安全点, 未持 timer_mutex): 阻塞至恢复, 不再 500ms 轮询唤醒
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        time_t current_time;
        time(&current_time);

        xSemaphoreTake(timer_mutex, portMAX_DELAY);

        timer_task_node_t *elt, *tmp;
        if (g_timer_manager.head && g_timer_manager.head->next_execution > current_time) {
            xSemaphoreGive(timer_mutex);
            vTaskDelay(100 / portTICK_PERIOD_MS);
            continue;
        }

        DL_FOREACH_SAFE(g_timer_manager.head, elt, tmp) {
            if (elt->next_execution > current_time) {
                break;
            }

            if (elt->task.enable) {
                joyinside_log_info("Excuting task: %s (ID: %u)", elt->task.name, elt->task.id);
                if (elt->task.callback) {
                    elt->task.callback(elt->task.user_data);
                }

                elt->last_executed = current_time;
                elt->execution_count++;

                if (elt->scheduler.type == TIMER_TYPE_ONESHOT) {
                    joyinside_log_info("Oneshot task %s completed, removing", elt->task.name);
                    DL_DELETE(g_timer_manager.head, elt);
                    g_timer_manager.task_count--;
                    free(elt);
                } else {
                    uint32_t old_time = elt->next_execution;
                    elt->next_execution = calculate_next_execution(&elt->scheduler, current_time);
                    DL_DELETE(g_timer_manager.head, elt);

                    int reinserted = 0;
                    timer_task_node_t *search, *search_tmp;
                    DL_FOREACH_SAFE(g_timer_manager.head, search, search_tmp) {
                        if (elt->next_execution <= search->next_execution) {
                            DL_PREPEND_ELEM(g_timer_manager.head, search, elt);
                            reinserted = 1;
                            break;
                        }
                    }
                    if (!reinserted) {
                        DL_APPEND(g_timer_manager.head, elt);
                    }

                    joyinside_log_info("Rescheduled task %s, next exec: %lu (was: %lu)", elt->task.name, elt->next_execution, old_time);
                }
            }
        }

        xSemaphoreGive(timer_mutex);
        // vTaskDelay(500 / portTICK_PERIOD_MS);

        if (g_timer_manager.head) {
            uint32_t sleep_time = (g_timer_manager.head->next_execution - current_time) * 1000;
            sleep_time = (sleep_time > TIMER_CHECK_INTERVAL_MS) ? TIMER_CHECK_INTERVAL_MS : sleep_time;
            vTaskDelay(sleep_time / portTICK_PERIOD_MS);
        } else {
            vTaskDelay(TIMER_CHECK_INTERVAL_MS / portTICK_PERIOD_MS);
        }
    }
}

/* 待机低功耗: 暂停(true)/恢复(false)调度任务。协作式——只置标志, 任务在循环顶部(未持锁的安全点)自行阻塞;
 * 恢复时清标志 + 发通知唤醒。水杯待机不需要定时/闹钟轮询, 停它省掉 500ms 周期唤醒。 */
void timer_scheduler_pause(bool pause)
{
    if (pause) {
        s_sched_paused = true;
    } else {
        s_sched_paused = false;
        if (s_sched_task) xTaskNotifyGive(s_sched_task);
    }
}

timer_task_t *create_timer_task(const char *name, timer_scheduler_t scheduler, timer_scheduler_callback callback, void *user_data)
{
    if (!g_timer_manager.initialized || !callback) {
        joyinside_log_err("Timer manager not initialized or invalid callback");
        return NULL;
    }

    if (!name || strlen(name) == 0 || strlen(name) >= TIMER_MAX_TASK_NAME_LEN) {
        joyinside_log_err("Invalid task name");
        return NULL;
    }

    if (g_timer_manager.task_count >= MAX_TIMER_TASK_COUNT) {
        joyinside_log_err("Task count exceeded the maximum limit");
        return NULL;
    }

    timer_task_node_t *new_node = malloc(sizeof(timer_task_node_t));
    if (!new_node) {
        joyinside_log_err("Memory allocation failed");
        return NULL;
    }

    xSemaphoreTake(timer_mutex, portMAX_DELAY);

    // 初始化任务信息
    new_node->task.id = g_timer_manager.next_task_id++;
    strncpy(new_node->task.name, name, sizeof(new_node->task.name) - 1);
    new_node->task.name[sizeof(new_node->task.name) - 1] = '\0';
    new_node->task.callback = callback;
    new_node->task.user_data = user_data;
    new_node->task.enable = true;

    new_node->scheduler = scheduler;
    new_node->last_executed = 0;
    new_node->execution_count = 0;

    time_t now;
    time(&now);
    new_node->next_execution = calculate_next_execution(&scheduler, now);

    // 将新任务添加到链表中
    timer_task_node_t *elt, *tmp = NULL;
    int inserted = 0;

    DL_FOREACH_SAFE(g_timer_manager.head, elt, tmp) {
        if (new_node->next_execution <= elt->next_execution) {
            DL_PREPEND_ELEM(g_timer_manager.head, elt, new_node);
            inserted = 1;
            break;
        }
    }

    if (!inserted) {
        DL_APPEND(g_timer_manager.head, new_node);
    }

    g_timer_manager.task_count++;

    joyinside_log_info("Created and sorted timer task: %s (ID: %u, Exec: %lu)", name, new_node->task.id, new_node->next_execution);

    xSemaphoreGive(timer_mutex);

    return &new_node->task;
}

timer_task_t *create_oneshot_task_delay(const char *name, uint32_t delay_seconds, timer_scheduler_callback timer_cb, void *user_data)
{
    timer_scheduler_t scheduler = {
        .type = TIMER_TYPE_ONESHOT,
        .config.oneshot.timestamp = 0
    };

    time_t now;
    time(&now);
    scheduler.config.oneshot.timestamp = now + delay_seconds;
    joyinside_log_warn("Create oneshot task: %s, delay: %u, timestamp: %lu", name, delay_seconds, scheduler.config.oneshot.timestamp);

    return create_timer_task(name, scheduler, timer_cb, user_data);
}

timer_task_t *create_oneshot_task_timestamp(const char *name, uint32_t timestamp, timer_scheduler_callback timer_cb, void *user_data)
{
    timer_scheduler_t scheduler = {
        .type = TIMER_TYPE_ONESHOT,
        .config.oneshot.timestamp = timestamp
    };
    return create_timer_task(name, scheduler, timer_cb, user_data);
}

esp_err_t timer_manager_init(void)
{
    if (g_timer_manager.initialized) {
        return ESP_FAIL;
    }

    timer_mutex = xSemaphoreCreateMutex();
    if (!timer_mutex) {
        return ESP_FAIL;
    }

    g_timer_manager.head = NULL;
    g_timer_manager.task_count = 0;
    g_timer_manager.next_task_id = 1;
    g_timer_manager.initialized = true;

    joyinside_log_info("Timer manager initialized with utlist sorted management");
    xTaskCreate(timer_scheduler_task, "timer_scheduler_task", 4096, NULL, 5, &s_sched_task);
    return ESP_OK;
}

#ifdef EVLOOP_REPORT

#include "evloop.h"

/**
 * @brief evloop定时器回调函数，用于检查和执行定时任务
 *
 * @param user_data 用户数据（未使用）
 */
static void timer_scheduler_evloop_callback(void *user_data)
{
    time_t current_time;
    time(&current_time);

    xSemaphoreTake(timer_mutex, portMAX_DELAY);

    timer_task_node_t *elt, *tmp;
    if (g_timer_manager.head && g_timer_manager.head->next_execution > current_time) {
        xSemaphoreGive(timer_mutex);
        return;
    }

    DL_FOREACH_SAFE(g_timer_manager.head, elt, tmp) {
        if (elt->next_execution > current_time) {
            break;
        }
        if (elt->next_execution < current_time - 60) {
            joyinside_log_info("Oneshot task %s completed, removing", elt->task.name);
            DL_DELETE(g_timer_manager.head, elt);
            g_timer_manager.task_count--;
            free(elt);
            break;
        }

        if (elt->task.enable) {
            joyinside_log_info("Executing task: %s (ID: %u)", elt->task.name, elt->task.id);
            if (elt->task.callback) {
                elt->task.callback(elt->task.user_data);
            }

            elt->last_executed = current_time;
            elt->execution_count++;

            if (elt->scheduler.type == TIMER_TYPE_ONESHOT) {
                joyinside_log_info("Oneshot task %s completed, removing", elt->task.name);
                DL_DELETE(g_timer_manager.head, elt);
                g_timer_manager.task_count--;
                free(elt);
            } else {
                uint32_t old_time = elt->next_execution;
                elt->next_execution = calculate_next_execution(&elt->scheduler, current_time);
                DL_DELETE(g_timer_manager.head, elt);

                int reinserted = 0;
                timer_task_node_t *search, *search_tmp;
                DL_FOREACH_SAFE(g_timer_manager.head, search, search_tmp) {
                    if (elt->next_execution <= search->next_execution) {
                        DL_PREPEND_ELEM(g_timer_manager.head, search, elt);
                        reinserted = 1;
                        break;
                    }
                }
                if (!reinserted) {
                    DL_APPEND(g_timer_manager.head, elt);
                }

                joyinside_log_info("Rescheduled task %s, next exec: %lu (was: %lu)", elt->task.name, elt->next_execution, old_time);
            }
        }
    }

    xSemaphoreGive(timer_mutex);
}

/**
 * @brief 使用evloop模式初始化定时器管理器
 *
 * @return esp_err_t ESP_OK表示成功，ESP_FAIL表示失败
 */
esp_err_t timer_manager_init_evloop(void)
{
    if (g_timer_manager.initialized) {
        return ESP_FAIL;
    }

    timer_mutex = xSemaphoreCreateMutex();
    if (!timer_mutex) {
        return ESP_FAIL;
    }

    g_timer_manager.head = NULL;
    g_timer_manager.task_count = 0;
    g_timer_manager.next_task_id = 1;
    g_timer_manager.initialized = true;

    // 获取全局evloop实例
    g_evloop_instance = get_global_evloop();
    if (!g_evloop_instance) {
        joyinside_log_err("Failed to get global evloop instance");
        return ESP_FAIL;
    }

    // 创建evloop定时器，每500ms检查一次
    g_timer_scheduler_evloop_timer = evloop_timer_create(
        g_evloop_instance,
        TIMER_CHECK_INTERVAL_MS,  // 500ms间隔
        1,                        // 重复执行
        timer_scheduler_evloop_callback,
        NULL,
        NULL
    );

    if (g_timer_scheduler_evloop_timer == 0) {
        joyinside_log_err("Failed to create evloop timer for timer scheduler");
        return ESP_FAIL;
    }

    joyinside_log_info("Timer manager initialized with evloop mode (timer ID: %llu)", g_timer_scheduler_evloop_timer);
    return ESP_OK;
}

/**
 * @brief 停止evloop模式的定时器管理器
 *
 * @return esp_err_t ESP_OK表示成功
 */
esp_err_t timer_manager_stop_evloop(void)
{
    if (g_timer_scheduler_evloop_timer && g_evloop_instance) {
        evloop_timer_cancel(g_evloop_instance, g_timer_scheduler_evloop_timer);
        g_timer_scheduler_evloop_timer = 0;
        joyinside_log_info("Timer scheduler evloop timer stopped");
    }
    return ESP_OK;
}

#endif
