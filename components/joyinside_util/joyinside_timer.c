/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include <esp_timer.h>
#include <esp_err.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "joyinside_err.h"
#include "joyinside_log.h"

#include "joyinside_mutex.h"
#include "joyinside_time.h"

#include "utlist.h"

#include "joyinside_timer.h"

//typedef struct joyinside_timer joyinside_timer_t;
//typedef void (*joyinside_timer_timeout_fn)(joyinside_timer_t *, void *);

struct joyinside_timer {
    char name[8];
    uint64_t at;
    joyinside_timer_timeout_fn fn;
    void *params;
    struct joyinside_timer *next, *prev;
};

struct joyinside_timer_global {
    esp_timer_handle_t handle;
    struct joyinside_timer *head;
    joyinside_mutex_t *mutex;
};

static struct joyinside_timer_global *_global_timer = NULL;

static int timer_update()
{
    uint64_t update_ms = 1;
    if (!_global_timer || !_global_timer->head) {
        return 0;
    }
    uint64_t now = joyinside_get_tick_ms();
    if ( (_global_timer->head)->at >= now ) {
        update_ms = _global_timer->head->at - now;
        update_ms = (update_ms == 0) ? 1 : update_ms;
    }
    //printf("start once: %llu.\n", update_ms);
    esp_timer_stop(_global_timer->handle);
    return esp_timer_start_once(_global_timer->handle, update_ms*1000);
}

static void _global_timer_callback(void *arg)
{
    joyinside_timer_t *t, *tmp;
    uint64_t now = 0;
    joyinside_timer_t *call_head = NULL;
    joyinside_mutex_lock(_global_timer->mutex);
    DL_FOREACH_SAFE(_global_timer->head, t, tmp) {
        now = joyinside_get_tick_ms();
        if (t->at > now) {
            break;
        }

        if (t->fn) {
            DL_DELETE(_global_timer->head, t);
            t->prev = t->next = NULL;
            LL_APPEND(call_head, t);
        }
    }
    joyinside_mutex_unlock(_global_timer->mutex);

    LL_FOREACH_SAFE(call_head, t, tmp) {
        t->next = t->prev = NULL;
        if (t->fn) {
            joyinside_log_verbose("Run the timer(%s)..", t->name);
            t->fn(t, t->params);
        }
    }
    timer_update();

    return;
}

int joyinside_timer_init()
{
    int ret = JOYINSIDE_OK;
    if (_global_timer) {
        return ret;
    }
    //_global_timer = (struct joyinside_timer_global *)malloc(sizeof(struct joyinside_timer_global));
    _global_timer = (struct joyinside_timer_global *)heap_caps_malloc(sizeof(struct joyinside_timer_global), MALLOC_CAP_SPIRAM);
    if (!_global_timer) {
        joyinside_log_err("OOM at alloc global timer.");
        ret = JOYINSIDE_ERR_NO_MEM;
        goto joyinside_timer_init_fail;
    }

    esp_timer_init();
    _global_timer->head = NULL;
    _global_timer->mutex = joyinside_mutex_create();
    if (!_global_timer->mutex) {
        joyinside_log_err("xSemaphoreCreateMutex err.");
        ret = JOYINSIDE_ERR_FAIL;
        goto joyinside_timer_init_fail;
    }

    esp_timer_create_args_t timer_args = {
        .callback = &_global_timer_callback, // 设置回调函数
        .arg = NULL,                 // 可向回调函数传递参数
        .name = "_global_timer"  // 定时器名称（可选，调试用）
    };

    ret = esp_timer_create(&timer_args, &_global_timer->handle);
    if (ret != ESP_OK) {
        joyinside_log_err("esp_timer_create create err %d.", ret);
        goto joyinside_timer_init_fail;
    }

    return JOYINSIDE_OK;

joyinside_timer_init_fail:

    if (_global_timer->mutex) {
        joyinside_mutex_destory(_global_timer->mutex);
    }

    if (_global_timer) {
        free(_global_timer);
    }

    return ret;
}

void joyinside_timer_deinit()
{
    if (!_global_timer) {
        return;
    }
    joyinside_mutex_destory(_global_timer->mutex);
    esp_timer_deinit();
    return;
}

static int timer_cmp(joyinside_timer_t *t1, joyinside_timer_t *t2)
{
    if (t1->at == t2->at) {
        return 0;
    }
    if (t1->at > t2->at) {
        return 1;
    }
    return -1;
}

int joyinside_timer_start(joyinside_timer_t *timer, uint64_t delay_ms)
{
    if (!timer) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }

    timer->at = joyinside_get_tick_ms() + delay_ms;

    /* 全程持锁:若 timer 已在链表中,先摘除再重新按序插入,
     * 避免锁外清零 prev/next 与并发操作造成链表断裂或重复插入。 */
    joyinside_mutex_lock(_global_timer->mutex);
    if (_global_timer->head && timer->prev != NULL) {
        DL_DELETE(_global_timer->head, timer);
    }
    timer->prev = NULL;
    timer->next = NULL;
    DL_INSERT_INORDER((_global_timer->head), timer, timer_cmp);
    joyinside_mutex_unlock(_global_timer->mutex);

    if (_global_timer->head == timer) {
        return timer_update();
    }
    return JOYINSIDE_OK;
}

int joyinside_timer_stop(joyinside_timer_t *timer)
{
    if (!timer) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    
    int update = 0;
    int ret = 0;

    /* 判断与摘除必须在同一临界区内,避免与 _global_timer_callback 并发时
     * 二次删除已摘除节点破坏链表。 */
    joyinside_mutex_lock(_global_timer->mutex);
    if (timer == _global_timer->head) {
        update = 1;
    }
    if (_global_timer->head && timer->prev != NULL) {
        DL_DELETE(_global_timer->head, timer);
        timer->prev = timer->next = NULL;
    }
    joyinside_mutex_unlock(_global_timer->mutex);

    if (update) {
        joyinside_log_verbose(">>>> timer stop updata...");
        ret = timer_update();
    }
    return ret;
}

int joyinside_timer_reset(joyinside_timer_t *timer, uint64_t delay_ms)
{
    if (!timer) {
        joyinside_log_err("Timer reset params invaled");
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    
    int update = 0, ret = 0;

    /* 判断与摘除必须在同一临界区内完成,否则与 _global_timer_callback
     * 等其他线程并发时,锁外判断"节点在链表中"通过后节点可能已被摘除,
     * 随后二次 DL_DELETE 已摘除节点会破坏链表指针,导致野指针崩溃。 */
    joyinside_mutex_lock(_global_timer->mutex);
    if (timer == _global_timer->head) {
        update = 1;
    }
    if (_global_timer->head && timer->prev != NULL) {
        DL_DELETE(_global_timer->head, timer);
        timer->prev = timer->next = NULL;
    }
    joyinside_mutex_unlock(_global_timer->mutex);

    if (delay_ms <= 0) {
        timer->at = joyinside_get_tick_ms();
        joyinside_mutex_lock(_global_timer->mutex);
        DL_INSERT_INORDER(_global_timer->head, timer, timer_cmp);
        joyinside_mutex_unlock(_global_timer->mutex);
        update = 1;
    } else {
        ret = joyinside_timer_start(timer, delay_ms);
        if (timer == _global_timer->head) {
            update = 0;
        }
    }
    if (!ret && update) {
        ret = timer_update();
    }
    //joyinside_mutex_unlock(_global_timer->mutex);
    //joyinside_timer_debug_check();
    return ret;
}

joyinside_timer_t *joyinside_timer_create(char *name,
        uint64_t delay_ms, joyinside_timer_timeout_fn fn, void *params)
{
    if (!fn) {
        joyinside_log_err("joyinside_timer_create not process function.");
        return NULL;
    }

    //joyinside_timer_t *timer = (joyinside_timer_t *)malloc(sizeof(struct joyinside_timer));
    joyinside_timer_t *timer = (joyinside_timer_t *)heap_caps_malloc(sizeof(struct joyinside_timer), MALLOC_CAP_SPIRAM);
    if ( !timer ) {
        joyinside_log_err("OOM at alloc timer :%s", name);
        return NULL;
    }
    memset(timer, 0x00, sizeof(joyinside_timer_t));

    timer->fn = fn;
    timer->params = params;
    timer->prev = NULL;
    timer->next = NULL;
    strncpy(timer->name, name, sizeof(timer->name)-1);

    if (delay_ms > 0) {
        int ret = joyinside_timer_start(timer, delay_ms);
        if ( ret != JOYINSIDE_ERR_OK ) {
            //free(timer);
            return NULL;
        }
    }
    return timer;
}

void joyinside_timer_free(joyinside_timer_t *timer)
{
    if (!timer) 
        return;
    joyinside_timer_stop(timer);
    free(timer);
    return;
}

void joyinside_timer_debug_check()
{
    joyinside_log_verbose("joyinside_timer_debug_check start.");
    if ( !_global_timer->head ) {
        joyinside_log_info("Not the timer hander, please check the source code");
        return;
    }

    uint64_t now = joyinside_get_tick_ms(), msec = 0;
    joyinside_timer_t *t = _global_timer->head;
    DL_FOREACH(_global_timer->head, t) {
        msec = 0;
        if (t->at > now) {
            msec = t->at - now;
        }
        joyinside_log_verbose("The timer(%s) run after %lldms\n", t->name, msec);
    }
    joyinside_log_verbose("joyinside_timer_debug_check end.");
    return;
}

