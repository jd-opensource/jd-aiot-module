

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include <esp_timer.h>
#include <esp_err.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "joyinside_log.h"

#include "joyinside_mutex.h"
#include "joyinside_time.h"

#include "utlist.h"

#include "joyinside_timer.h"

static const char *TAG = "js_timer";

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

struct joyinside_timer_global *global_timer = NULL;

static esp_err_t timer_update()
{
    uint64_t update_ms = 1;
    if (!global_timer || !global_timer->head) {
        return ESP_OK;
    }
    uint64_t now = joyinside_get_tick_ms();
    if ( (global_timer->head)->at >= now ) {
        update_ms = global_timer->head->at - now;
        update_ms = (update_ms == 0) ? 1 : update_ms;
    }
    //printf("start once: %llu.\n", update_ms);
    esp_err_t stop_ret = esp_timer_stop(global_timer->handle);
    if (stop_ret != ESP_OK && stop_ret != ESP_ERR_INVALID_STATE) {
        /* INVALID_STATE = 未运行,正常; 其他失败不可静默 (review TM2) */
        joyinside_log_warn(TAG, "timer_update: esp_timer_stop failed %d", stop_ret);
    }
    return esp_timer_start_once(global_timer->handle, update_ms*1000);
}

static void global_timer_callback(void *arg)
{
    joyinside_timer_t *t, *tmp;
    uint64_t now = 0;
    joyinside_timer_t *call_head = NULL;
    joyinside_mutex_lock(global_timer->mutex);
    DL_FOREACH_SAFE(global_timer->head, t, tmp) {
        now = joyinside_get_tick_ms();
        if (t->at > now) {
            break;
        }

        if (t->fn) {
            DL_DELETE(global_timer->head, t);
            t->prev = t->next = NULL;
            LL_APPEND(call_head, t);
        }
    }
    joyinside_mutex_unlock(global_timer->mutex);

    LL_FOREACH_SAFE(call_head, t, tmp) {
        t->next = t->prev = NULL;
        if (t->fn) {
            //joyinside_log_verbose("Run the timer(%s)..", t->name);
            t->fn(t, t->params);
        }
    }
    timer_update();

    return;
}

esp_err_t joyinside_timer_init(void)
{
    esp_err_t ret = ESP_OK;
    if (global_timer) {
        return ret;
    }
    global_timer = (struct joyinside_timer_global *)calloc(1, sizeof(struct joyinside_timer_global));
    if (!global_timer) {
        joyinside_log_err(TAG, "OOM at alloc global timer.");
        ret = ESP_ERR_NO_MEM;
        goto joyinside_timer_init_fail;
    }

    // esp_timer 子系统由 ESP-IDF 启动流程在 app_main 前已自动初始化, 这里无需再 init
    // (再调只会打印 "Task is already initialized" 的 E 日志)。定时器实际依赖的是下面的
    // esp_timer_create()，与子系统 init 无关。
    global_timer->head = NULL;
    global_timer->mutex = joyinside_mutex_create();
    if (!global_timer->mutex) {
        joyinside_log_err(TAG, "xSemaphoreCreateMutex err.");
        ret = ESP_FAIL;
        goto joyinside_timer_init_fail;
    }

    esp_timer_create_args_t timer_args = {
        .callback = &global_timer_callback, // 设置回调函数
        .arg = NULL,                 // 可向回调函数传递参数
        .name = "global_timer"  // 定时器名称（可选，调试用）
    };

    ret = esp_timer_create(&timer_args, &global_timer->handle);
    if (ret != ESP_OK) {
        joyinside_log_err(TAG, "esp_timer_create create err %d.", ret);
        goto joyinside_timer_init_fail;
    }

    return ESP_OK;

joyinside_timer_init_fail:

    if (global_timer) {
        if (global_timer->handle) {
            esp_timer_delete(global_timer->handle);
        }
        if (global_timer->mutex) {
            joyinside_mutex_destroy(global_timer->mutex);
        }
        free(global_timer);
        global_timer = NULL;
    }

    return ret;
}

void joyinside_timer_deinit()
{
    if (!global_timer) {
        return;
    }
    if (global_timer->handle) {
        esp_timer_delete(global_timer->handle);
        global_timer->handle = NULL;
    }
    if (global_timer->mutex) {
        joyinside_mutex_destroy(global_timer->mutex);
        global_timer->mutex = NULL;
    }
    free(global_timer);
    global_timer = NULL;
    // 不 esp_timer_deinit(): 子系统由系统持有, 我们没 init 也不应 deinit, 否则会误关系统定时器服务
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

// ============================================================================
// 链表操作的内部 helper —— 调用方必须已持 global_timer->mutex。
//
// 为何存在: start/stop/reset 原先把"判断在不在链表(prev!=NULL) + DL_DELETE/DL_INSERT +
// prev/next 清零"拆成锁外判断 + 锁内单步 + 锁外清指针三段, 非原子。多个上下文(WS 任务 /
// esp_timer 任务 / event 任务)并发操作同一节点(如 chat_timer 被 set_chat_timer 高频 reset)时,
// 会出现"双重 DL_DELETE 用陈旧 prev/next 缝错邻居" → 链表自指/悬挂 → global_timer_callback 的
// DL_FOREACH 成环(看门狗复位)或解引用崩溃。因这条链表全系统共用(chat_timer/重连等), 一坏全崩。
// 修法: 把整个"删+插+清指针"收进同一把锁, 做成原子。mutex 不可重入, 故抽出这两个不加锁的 helper
// 供三个公有函数在最外层锁一次后复用, 避免嵌套上锁死锁。
// ============================================================================

// 若节点在链表中(utlist DL 语义: 在链表则 prev 必非 NULL, 摘除/新建则为 NULL)则摘除并清指针。幂等。
static void timer_remove_locked(joyinside_timer_t *timer)
{
    if (global_timer->head && timer->prev != NULL) {
        DL_DELETE(global_timer->head, timer);
        timer->prev = timer->next = NULL;
    }
}

// 按到期时间有序插入。调用前该节点必须不在链表中(prev/next 会被重置)。
static void timer_insert_locked(joyinside_timer_t *timer, uint64_t delay_ms)
{
    timer->at = joyinside_get_tick_ms() + delay_ms;
    timer->prev = NULL;
    timer->next = NULL;
    DL_INSERT_INORDER(global_timer->head, timer, timer_cmp);
}

esp_err_t joyinside_timer_start(joyinside_timer_t *timer, uint64_t delay_ms)
{
    if (!timer) {
        return ESP_ERR_INVALID_ARG;
    }
    joyinside_mutex_lock(global_timer->mutex);
    timer_insert_locked(timer, delay_ms);
    joyinside_mutex_unlock(global_timer->mutex);
    // 重新编程底层 esp_timer 到当前最早到期节点。始终调用(即便本节点非最早): 只是按 head->at
    // 重新武装同一截止时间, 无害, 换来不必追踪"head 是否变化"的易错逻辑。timer_update 只读 head +
    // 操作 esp_timer(其回调在无 esp_timer 锁时才跑), 放锁后调用不会与本锁死锁。
    return timer_update();
}

esp_err_t joyinside_timer_stop(joyinside_timer_t *timer)
{
    if (!timer) {
        return ESP_ERR_INVALID_ARG;
    }
    joyinside_mutex_lock(global_timer->mutex);
    timer_remove_locked(timer);
    joyinside_mutex_unlock(global_timer->mutex);
    return timer_update();
}

esp_err_t joyinside_timer_reset(joyinside_timer_t *timer, uint64_t delay_ms)
{
    if (!timer) {
        joyinside_log_err(TAG, "Timer reset params invaled");
        return ESP_ERR_INVALID_ARG;
    }
    // ★原子 remove+insert: 整段在同一把锁内, 关闭并发 reset 同一节点损坏共享链表的竞态(评审P2/HIGH-1)。
    joyinside_mutex_lock(global_timer->mutex);
    timer_remove_locked(timer);
    timer_insert_locked(timer, delay_ms > 0 ? delay_ms : 0);
    joyinside_mutex_unlock(global_timer->mutex);
    return timer_update();
}


joyinside_timer_t *joyinside_timer_create(char *name,
        uint64_t delay_ms, joyinside_timer_timeout_fn fn, void *params)
{
    if (!fn) {
        joyinside_log_err(TAG, "joyinside_timer_create not process function.");
        return NULL;
    }

    joyinside_timer_t *timer = (joyinside_timer_t *)malloc(sizeof(struct joyinside_timer));
    if ( !timer ) {
        joyinside_log_err(TAG, "OOM at alloc timer :%s", name);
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
        if ( ret != ESP_OK ) {
            /* start 失败必须释放: 调用方拿不到指针无法自行 free, 否则确定性泄漏
               一个 struct joyinside_timer。stop 已在 start 失败路径内由 timer_update
               保守处理, 这里只需 free 控制结构。 */
            free(timer);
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
    joyinside_log_info(TAG, "joyinside_timer_debug_check start.");
    if ( !global_timer->head ) {
        joyinside_log_info(TAG, "Not the timer hander, please check the source code");
        return;
    }

    uint64_t now = joyinside_get_tick_ms(), msec = 0;
    joyinside_timer_t *t = global_timer->head;
    DL_FOREACH(global_timer->head, t) {
        msec = 0;
        if (t->at > now) {
            msec = t->at - now;
        }
        joyinside_log_info(TAG, "The timer(%s) run after %lldms\n", t->name, msec);
    }
    joyinside_log_info(TAG, "joyinside_timer_debug_check end.");
    return;
}

