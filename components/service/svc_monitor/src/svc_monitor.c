#include "svc_monitor.h"
#include "app_task.h"
#include "app_task_prio.h"
#include "app_mem.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"   /* xTaskGetIdleTaskHandleForCore() */

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "joyinside_log.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define NCORES           configNUMBER_OF_CORES
#define MON_INTERVAL_MS  10000   /* report cadence; also the CPU-averaging window */
#define MON_STEADY_MS    30000    /* steady-state heartbeat: emit even if nothing changed */
#define MON_CPU_PCT       5      /* per-core CPU% delta that warrants an immediate line */
#define MON_MEM_PCT       5      /* heap free % delta that warrants an immediate line */
#define STACK_WARN_FREE  512      /* report only when a task's free stack drops below this (bytes) */
#define STACK_WARN_DEDUP_B 32     /* re-warn only if the tightest task's high-water worsens by more than this */
#define STACK_WARN_MS    60000    /* per-report throttle: one warn line max per 60 s */

static const char *TAG = "monitor";

typedef struct {
    TaskHandle_t idle[NCORES];          /* per-core idle task handles (pinned, stable after boot) */
    uint32_t     prev_idle_rt[NCORES];  /* idle run-time counter at previous sample */
    uint32_t     prev_total_rt;         /* wall-clock run-time counter at previous sample */
    bool         have_prev;
    TaskHandle_t task;
    int64_t      last_stack_warn_ms;   /* throttle: last stack-warn line (esp_timer ms) */
    char         last_warn_name[configMAX_TASK_NAME_LEN]; /* last warned task */
    unsigned     last_warn_free;       /* last warned free-bytes; re-warn only on worsening */
    /* Steady-state report suppression: emit only on meaningful change, or a
       MON_STEADY_MS heartbeat. First sample always emits. */
    int64_t      last_report_ms;
    unsigned     last_load[NCORES];
    int          last_sram_free;
    int          last_psram_free;
    bool         report_inited;
} mon_ctx_t;

static mon_ctx_t s_mon;

/* Sample per-core idle run-time + total from ONE uxTaskGetSystemState() call
   (same units, so the idle/total ratio is clock-independent). Returns false
   on OOM or an empty snapshot. */
static bool mon_sample_cpu(const mon_ctx_t *c, uint32_t out_idle[], uint32_t *out_total)
{
    /* 一次快照采集各核心空闲计数和总运行时间。 */
    /* 预留任务新增余量，快照空间不足时跳过本轮。 */
    UBaseType_t cap = uxTaskGetNumberOfTasks() + 4;
    TaskStatus_t *arr = app_mem_alloc(sizeof(TaskStatus_t) * cap);
    if (!arr) {
        return false;
    }

    uint32_t total = 0;
    UBaseType_t got = uxTaskGetSystemState(arr, cap, &total);
    if (got == 0) {
        app_mem_free(arr);
        return false;
    }

    for (int core = 0; core < NCORES; core++) {
        out_idle[core] = 0;
    }
    for (UBaseType_t i = 0; i < got; i++) {
        for (int core = 0; core < NCORES; core++) {
            if (arr[i].xHandle == c->idle[core]) {
                out_idle[core] = arr[i].ulRunTimeCounter;
            }
        }
    }
    *out_total = total;

    app_mem_free(arr);
    return true;
}

/* Warn (throttled) when the smallest task stack margin drops below
   STACK_WARN_FREE bytes; usStackHighWaterMark is in words (print bytes). */
static void mon_check_stacks(mon_ctx_t *c)
{
    /* 查找栈余量最小的任务，并按恶化程度限频告警。 */
    UBaseType_t cap = uxTaskGetNumberOfTasks() + 4;
    TaskStatus_t *arr = app_mem_alloc(sizeof(TaskStatus_t) * cap);
    if (!arr) {
        return;
    }
    uint32_t total = 0;
    UBaseType_t got = uxTaskGetSystemState(arr, cap, &total);
    if (got == 0) {
        app_mem_free(arr);
        return;
    }
    unsigned min_free = (unsigned)-1;
    const char *min_name = "?";
    for (UBaseType_t i = 0; i < got; i++) {
        unsigned free_b = (unsigned)arr[i].usStackHighWaterMark * sizeof(StackType_t);
        if (free_b < min_free) {
            min_free = free_b;
            min_name = arr[i].pcTaskName;
        }
    }
    app_mem_free(arr);
    if (min_free >= STACK_WARN_FREE) {
        return;
    }
    /* 仅在最紧张任务变化或余量明显恶化时重新告警。 */
    bool same_task = (c->last_warn_name[0] != '\0' &&
                      strncmp(c->last_warn_name, min_name, sizeof(c->last_warn_name)) == 0);
    bool worsened = (c->last_warn_free == 0) ||
                    (min_free + STACK_WARN_DEDUP_B < c->last_warn_free);
    if (same_task && !worsened) {
        return;
    }
    int64_t now = esp_timer_get_time() / 1000;
    if (now - c->last_stack_warn_ms >= STACK_WARN_MS) {
        c->last_stack_warn_ms = now;
        strncpy(c->last_warn_name, min_name, sizeof(c->last_warn_name) - 1);
        c->last_warn_name[sizeof(c->last_warn_name) - 1] = '\0';
        c->last_warn_free = min_free;
        joyinside_log_warn(TAG, "stack warn: '%s' only %u B free (high-water < %d B)",
                 min_name, min_free, STACK_WARN_FREE);
    }
}

/* One report line: per-core CPU load over the last interval plus both heaps
   (free / min / largest). CPU shows "--" until the first full interval. */
static void mon_report(mon_ctx_t *c)
{
    /* 计算采样窗口内的 CPU 负载和当前内存状态。 */
    uint32_t idle[NCORES], total;
    unsigned load0 = 0, load1 = 0;
    bool have_cpu = false;
    if (mon_sample_cpu(c, idle, &total)) {
        if (c->have_prev) {
            uint32_t d_total = total - c->prev_total_rt;  /* 无符号差值可跨越计数回绕 */
            if (d_total > 0) {
                unsigned load[NCORES];
                for (int core = 0; core < NCORES; core++) {
                    uint32_t d_idle = idle[core] - c->prev_idle_rt[core];
                    /* 空闲计数因舍入超过总量时按 0% 负载处理。 */
                    load[core] = (d_idle >= d_total) ? 0u : (100u - (unsigned)((uint64_t)d_idle * 100u / d_total));
                }
                load0 = load[0];
#if NCORES >= 2
                load1 = load[1];
#endif
                have_cpu = true;
            }
        }
        /* 仅在有效采样后更新基线，失败时保留上次有效窗口。 */
        memcpy(c->prev_idle_rt, idle, sizeof(c->prev_idle_rt));
        c->prev_total_rt = total;
        c->have_prev = true;
    }

    char cpu[24];
    if (have_cpu) {
        snprintf(cpu, sizeof(cpu), "c0=%u%% c1=%u%%", load0, load1);
    } else {
        snprintf(cpu, sizeof(cpu), "c0=-- c1=--");
    }
    int sram_free  = (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    int psram_free = (int)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);

    /* 指标明显变化或到达心跳周期时才输出。 */
    int64_t now_ms = esp_timer_get_time() / 1000;
    bool cpu_changed = !c->report_inited
        || (have_cpu && (abs((int)load0 - (int)c->last_load[0]) >= MON_CPU_PCT
                      || abs((int)load1 - (int)c->last_load[1]) >= MON_CPU_PCT));
    bool mem_changed = !c->report_inited
        || (c->last_sram_free  > 0 && abs(sram_free  - c->last_sram_free)  * 100 / c->last_sram_free  >= MON_MEM_PCT)
        || (c->last_psram_free > 0 && abs(psram_free - c->last_psram_free) * 100 / c->last_psram_free >= MON_MEM_PCT);
    bool heartbeat = !c->report_inited || (now_ms - c->last_report_ms >= MON_STEADY_MS);
    if (!(cpu_changed || mem_changed || heartbeat)) {
        return;
    }
    c->last_report_ms   = now_ms;
    c->last_load[0]     = load0;
    c->last_load[1]     = load1;
    c->last_sram_free   = sram_free;
    c->last_psram_free  = psram_free;
    c->report_inited    = true;

    joyinside_log_info(TAG,
                       "CPU %s | SRAM free=%d min=%d lrg=%d | PSRAM free=%d min=%d lrg=%d",
                       cpu,
                       sram_free,
                       (int)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                       (int)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                       psram_free,
                       (int)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM),
                       (int)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
}

static void mon_task(void *arg)
{
    /* 以固定低频周期采集系统负载和任务栈余量。 */
    mon_ctx_t *c = (mon_ctx_t *)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(MON_INTERVAL_MS));
        mon_report(c);
        mon_check_stacks(c);
    }
}

static esp_err_t svc_monitor_init(void *ctx)
{
    /* 缓存各核心空闲任务句柄作为 CPU 负载基线。 */
    mon_ctx_t *c = (mon_ctx_t *)ctx;
    /* 服务初始化时调度器已运行，空闲任务句柄保持稳定。 */
    for (int core = 0; core < NCORES; core++) {
        c->idle[core] = xTaskGetIdleTaskHandleForCore(core);
    }
    joyinside_log_info(TAG, "Init 'svc_monitor': report every %d ms", MON_INTERVAL_MS);
    return ESP_OK;
}

static esp_err_t svc_monitor_start(void *ctx)
{
    /* 创建运行于 PSRAM 栈的低优先级监控任务。 */
    mon_ctx_t *c = (mon_ctx_t *)ctx;
    const app_task_spec_t spec = {
        .name        = "monitor",
        .fn          = mon_task,
        .stack_bytes = APP_TASK_STACK_MONITOR,
        .priority    = APP_TASK_PRIO_MONITOR,
        .core_id     = APP_TASK_CORE_ANY,
        .caps        = MALLOC_CAP_SPIRAM,   /* PSRAM 栈 */
    };
    return app_task_create(&spec, c, &c->task);
}

static const app_service_t s_service = {
    .name   = "svc_monitor",
    .init   = svc_monitor_init,
    .start  = svc_monitor_start,
    .stop   = NULL,
    .deinit = NULL,
    .ctx    = &s_mon,
};

const app_service_t *svc_monitor_service(void)
{
    /* 返回系统监控服务注册信息。 */
    return &s_service;
}
