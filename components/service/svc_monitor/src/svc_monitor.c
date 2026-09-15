#include "svc_monitor.h"
#include "app_task.h"
#include "app_task_prio.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h" /* ulTaskGetIdleRunTimeCounterForCore() 声明 */

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "joyinside_log.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define NCORES          configNUMBER_OF_CORES
#define MON_INTERVAL_MS 10000 /* 上报周期，也是 CPU 平均窗口。 */
#define MON_STEADY_MS   30000 /* 指标未变化时的稳态心跳周期。 */
#define MON_CPU_PCT     5     /* 触发立即输出的单核 CPU 百分比变化阈值。 */
#define MON_MEM_PCT     5     /* 触发立即输出的堆空闲比例变化阈值。 */

static const char *TAG = "monitor"; /* 日志模块标签。 */

/* 资源监控服务运行上下文。 */
typedef struct
{
    uint32_t prev_idle_rt[NCORES]; /* 上次采样的各核心空闲运行计数，用于求差计算负载。 */
    uint32_t prev_total_rt;        /* 上次采样的总运行计数，与空闲计数同源同宽度。 */
    bool have_prev;                /* 是否已有上一窗口基线，首个周期前 CPU 显示“--”。 */
    TaskHandle_t task;             /* 监控服务任务句柄。 */
    int64_t last_report_ms;        /* 上次输出时刻，单位为 esp_timer 毫秒。 */
    unsigned last_load[NCORES];    /* 上次输出的各核心负载，用于变化门控。 */
    int last_sram_free;            /* 上次输出的内部 RAM 空闲字节数。 */
    int last_psram_free;           /* 上次输出的 PSRAM 空闲字节数。 */
    bool report_inited;            /* 是否已输出过，未输出时首轮强制打印。 */
} mon_ctx_t;

static mon_ctx_t s_mon; /* 资源监控服务的唯一运行上下文。 */

/**
 * @brief 采集本窗口末尾的各核心空闲计数与总运行计数，供 CPU 负载换算。
 *
 * @param[out] out_idle 各核心空闲运行计数，单位为微秒，按 32 位自然回绕。
 * @param[out] out_total 总运行计数，与空闲计数同源同宽度。
 * @return 无。
 * @note 内部临界区只读取单个计数，不再整段关中断遍历任务链表和任务栈。
 */
static void mon_sample_counters(uint32_t out_idle[], uint32_t *out_total)
{
    for (int core = 0; core < NCORES; core++) /* core 表示当前采样的 CPU 核心编号。 */
    {
        out_idle[core] = (uint32_t)ulTaskGetIdleRunTimeCounterForCore(core);
    }

    /* 运行时间统计使用 esp_timer 微秒，取低 32 位以匹配空闲计数的回绕周期。 */
    *out_total = (uint32_t)esp_timer_get_time();
}

/**
 * @brief 汇总上一采样周期的各核心 CPU 负载及两类堆状态并择机输出。
 *
 * @param[in,out] c 监控上下文，用于更新采样基线并缓存本次输出值。
 * @return 无。
 */
static void mon_report(mon_ctx_t *c)
{
    uint32_t idle[NCORES], /* 本次采样的各核心空闲运行计数。 */
             total;        /* 本次采样的总运行计数。 */
    unsigned load0 = 0, /* 核心 0 的本窗口负载百分比。 */
             load1 = 0; /* 核心 1 的本窗口负载百分比。 */
    bool have_cpu = false; /* 本轮是否得到有效 CPU 负载。 */

    mon_sample_counters(idle, &total);

    /* 已有上一窗口基线时计算本轮 CPU 负载。 */
    if (c->have_prev)
    {
        uint32_t d_total = total - c->prev_total_rt; /* 可跨越 32 位回绕的总运行计数差。 */

        /* 总运行计数有增量时，当前窗口可用于负载计算。 */
        if (d_total > 0)
        {
            unsigned load[NCORES]; /* 本轮各核心负载百分比。 */

            for (int core = 0; core < NCORES; core++) /* core 表示当前计算的 CPU 核心编号。 */
            {
                uint32_t d_idle = idle[core] - c->prev_idle_rt[core]; /* 当前核心的空闲计数差。 */

                /* 空闲计数因舍入达到或超过总量时按 0% 负载处理，否则换算忙碌比例。 */
                load[core] = (d_idle >= d_total) ? 0u : (100u - (unsigned)((uint64_t)d_idle * 100u / d_total));
            }

            load0 = load[0];
#if NCORES >= 2
            load1 = load[1];
#endif
            have_cpu = true;
        }
    }

    memcpy(c->prev_idle_rt, idle, sizeof(c->prev_idle_rt));
    c->prev_total_rt = total;
    c->have_prev = true;

    char cpu[24]; /* 格式化后的双核 CPU 负载文本。 */

    /* 本轮已有有效计数差时输出各核心负载。 */
    if (have_cpu)
    {
        snprintf(cpu, sizeof(cpu), "c0=%u%% c1=%u%%", load0, load1);
    }
    /* 首个完整采样周期前使用占位符。 */
    else
    {
        snprintf(cpu, sizeof(cpu), "c0=-- c1=--");
    }

    int sram_free = (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL); /* 当前内部 RAM 空闲字节数。 */
    int psram_free = (int)heap_caps_get_free_size(MALLOC_CAP_SPIRAM); /* 当前 PSRAM 空闲字节数。 */
    int64_t now_ms = esp_timer_get_time() / 1000;                    /* 当前监控时刻，单位为毫秒。 */

    /* 尚未输出，或 CPU 有效且任一核心变化达到阈值时，标记 CPU 指标变化。 */
    bool cpu_changed = !c->report_inited ||
                       (have_cpu &&
                        (abs((int)load0 - (int)c->last_load[0]) >= MON_CPU_PCT ||
                         abs((int)load1 - (int)c->last_load[1]) >= MON_CPU_PCT)); /* CPU 输出门控结果。 */

    /* 尚未输出，或 SRAM/PSRAM 基线有效且相应空闲比例变化达到阈值时，标记内存指标变化。 */
    bool mem_changed = !c->report_inited ||
                       (c->last_sram_free > 0 &&
                        abs(sram_free - c->last_sram_free) * 100 / c->last_sram_free >= MON_MEM_PCT) ||
                       (c->last_psram_free > 0 &&
                        abs(psram_free - c->last_psram_free) * 100 / c->last_psram_free >= MON_MEM_PCT); /* 内存输出门控结果。 */

    /* 尚未输出或距上次输出已达到稳态周期时触发心跳。 */
    bool heartbeat = !c->report_inited || (now_ms - c->last_report_ms >= MON_STEADY_MS); /* 心跳输出门控结果。 */

    /* CPU、内存均无明显变化且未到心跳周期时跳过输出。 */
    if (!(cpu_changed || mem_changed || heartbeat))
    {
        return;
    }

    c->last_report_ms = now_ms;
    c->last_load[0] = load0;
    c->last_load[1] = load1;
    c->last_sram_free = sram_free;
    c->last_psram_free = psram_free;
    c->report_inited = true;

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

/**
 * @brief 按固定低频周期采集系统负载与堆占用并择机输出。
 *
 * @param[in] arg 指向静态监控上下文 s_mon。
 * @return 无，任务不会返回。
 */
static void mon_task(void *arg)
{
    mon_ctx_t *c = (mon_ctx_t *)arg; /* 当前监控任务使用的服务上下文。 */

    for (;;)
    {
        vTaskDelay(pdMS_TO_TICKS(MON_INTERVAL_MS));
        mon_report(c);
    }
}

/**
 * @brief 初始化监控服务并记录采样周期。
 *
 * @param[in] ctx 静态监控上下文，当前无需读写。
 * @return ESP_OK。
 */
static esp_err_t svc_monitor_init(void *ctx)
{
    (void)ctx;
    joyinside_log_info(TAG, "Init 'svc_monitor': report every %d ms", MON_INTERVAL_MS);
    return ESP_OK;
}

/**
 * @brief 创建使用 PSRAM 栈的低优先级监控任务。
 *
 * @param[in,out] ctx 指向静态监控上下文，用于保存任务句柄。
 * @return 任务创建结果。
 */
static esp_err_t svc_monitor_start(void *ctx)
{
    mon_ctx_t *c = (mon_ctx_t *)ctx; /* 监控服务上下文。 */
    const app_task_spec_t spec =     /* 监控任务创建参数。 */
    {
        .name = "monitor",
        .fn = mon_task,
        .stack_bytes = APP_TASK_STACK_MONITOR,
        .priority = APP_TASK_PRIO_MONITOR,
        .core_id = APP_TASK_CORE_ANY,
        .caps = MALLOC_CAP_SPIRAM, /* 使用 PSRAM 作为任务栈。 */
    };

    return app_task_create(&spec, c, &c->task);
}

static const app_service_t s_service = /* 资源监控服务生命周期描述符。 */
{
    .name = "svc_monitor",
    .init = svc_monitor_init,
    .start = svc_monitor_start,
    .stop = NULL,
    .deinit = NULL,
    .ctx = &s_mon,
};

/**
 * @brief 获取系统监控服务描述符。
 *
 * @return 系统监控服务描述符。
 */
const app_service_t *svc_monitor_service(void)
{
    return &s_service;
}
