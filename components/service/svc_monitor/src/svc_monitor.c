/* ============================ 监控服务 框架卡 =============================
 * 职责：每 10 秒采一次 CPU 负载和两类堆占用，只在明显变化或到心跳周期时打日志。
 *
 *   来源（入口 1）               关键链路（本模块）                        去向（出口 1）
 * ① mon_task 每 10 秒 ──► mon_report ─┬─► mon_sample_take ─► 采样并算负载
 *                                    ├─► mon_should_report ─[有变化/到心跳]─► 输出
 *                                    └─► mon_commit_report ─► 更新比较基线
 *
 * [前置条件] 第一个周期没有上一窗口基线，CPU 显示为 --，但会强制输出一帧
 * 时序：init → start 建任务 → 每 10s 采样 → 负载变化 ≥5% 或 30s 心跳 → 打一行日志
 * 文件职责：svc_monitor.c 系统负载与堆占用的低频上报
 * ======================================================================== */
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

/* 本芯片的 CPU 核数。 */
#define NCORES                      configNUMBER_OF_CORES
/* 上报周期，同时也是 CPU 负载的平均窗口，单位毫秒。 */
#define MON_INTERVAL_MS             10000
/* 指标没变化时的心跳周期，单位毫秒。 */
#define MON_STEADY_MS               30000
/* 单核 CPU 百分比变化达到多少就立即输出。 */
#define MON_CPU_PCT                 5
/* 堆空闲比例变化达到多少就立即输出。 */
#define MON_MEM_PCT                 5
/* 格式化后的双核 CPU 负载文本放得下多少字节。 */
#define MON_CPU_TEXT_LEN            24

static const char *TAG = "monitor"; /* 日志模块标签。 */

/* 资源监控服务运行上下文。 */
typedef struct
{
    uint32_t prev_idle_rt[NCORES];  /* 上次采样的各核空闲运行计数，用来求差算负载 */
    uint32_t prev_total_rt;         /* 上次采样的总运行计数，与空闲计数同源同宽 */
    bool have_prev;                 /* 是否已有上一窗口基线；没有时 CPU 显示 -- */
    int64_t last_report_ms;         /* 上次输出时刻，单位毫秒 */
    unsigned last_load[NCORES];     /* 上次输出的各核负载，用来比较变化 */
    int last_sram_free;             /* 上次输出的内部 RAM 空闲字节数 */
    int last_psram_free;            /* 上次输出的 PSRAM 空闲字节数 */
    bool report_inited;             /* 是否已输出过；没输出过时首轮强制打印 */
} mon_ctx_t;

/* 一帧采集到的指标。 */
typedef struct
{
    unsigned load[NCORES];          /* 各核负载百分比 */
    bool have_cpu;                  /* 本窗口是否算出了有效负载 */
    int sram_free;                  /* 内部 RAM 空闲字节数 */
    int psram_free;                 /* PSRAM 空闲字节数 */
    int64_t now_ms;                 /* 当前监控时刻，单位毫秒 */
    char cpu[MON_CPU_TEXT_LEN];     /* 格式化后的 CPU 负载文本 */
} mon_sample_t;

static mon_ctx_t s_mon;             /* 资源监控服务的唯一运行上下文。 */

/* 入口前向声明：服务描述符引用它们，定义在文件末尾。 */
static esp_err_t svc_monitor_init(void *ctx);
static esp_err_t svc_monitor_start(void *ctx);

static const app_service_t s_service = /* 资源监控服务的回调与上下文。 */
{
    .name = "svc_monitor",
    .init = svc_monitor_init,
    .start = svc_monitor_start,
    .stop = NULL,
    .deinit = NULL,
    .ctx = &s_mon,
};

/**
 * @brief 采集本窗口末尾的各核空闲计数与总运行计数，供 CPU 负载换算。
 *
 * @param[out] out_idle 各核空闲运行计数，单位微秒，按 32 位自然回绕。
 * @param[out] out_total 总运行计数，与空闲计数同源同宽。
 * @return 无。
 */
static void mon_sample_counters(uint32_t out_idle[], uint32_t *out_total)
{
    for (int core = 0; core < NCORES; core++) /* core 是当前采样的核心编号。 */
    {
        out_idle[core] = (uint32_t)ulTaskGetIdleRunTimeCounterForCore(core);
    }

    /* 运行时间统计用 esp_timer 微秒，取低 32 位以匹配空闲计数的回绕周期。 */
    *out_total = (uint32_t)esp_timer_get_time();
}

/* 用本窗口采样和上一窗口基线算出各核负载；数据不够时返回 false。 */
static bool mon_calc_load(const mon_ctx_t *c, const uint32_t idle[], uint32_t total,
                         unsigned load[])
{
    /* 前置条件：还没有上一窗口基线时，算不出负载。 */
    if (!c->have_prev)
    {
        return false;
    }

    uint32_t d_total = total - c->prev_total_rt; /* 本窗口的总运行时间，可跨 32 位回绕 */

    /* 前置条件：总运行时间没有增量时，本窗口算不出负载。 */
    if (d_total == 0)
    {
        return false;
    }

    for (int core = 0; core < NCORES; core++) /* core 是当前计算的核心编号。 */
    {
        uint32_t d_idle = idle[core] - c->prev_idle_rt[core]; /* 本窗口该核的空闲时间 */

        /* 空闲时间因舍入达到或超过总量时按 0% 算，否则换算成忙碌比例。 */
        load[core] = (d_idle >= d_total) ? 0u
                                         : (100u - (unsigned)((uint64_t)d_idle * 100u / d_total));
    }
    return true;
}

/* 记住本窗口采样，作为下个窗口的基线。 */
static void mon_update_baseline(mon_ctx_t *c, const uint32_t idle[], uint32_t total)
{
    memcpy(c->prev_idle_rt, idle, sizeof(c->prev_idle_rt));
    c->prev_total_rt = total;
    c->have_prev = true;
}

/* 把各核负载格式化成 "c0=x% c1=y%"；没有有效数据时填占位符。 */
static void mon_format_cpu(char *cpu, size_t len, bool have_cpu, const unsigned load[])
{
    /* 前置条件：本轮没有有效负载时，用占位符。 */
    if (!have_cpu)
    {
        snprintf(cpu, len, "c0=-- c1=--");
        return;
    }
#if NCORES >= 2
    snprintf(cpu, len, "c0=%u%% c1=%u%%", load[0], load[1]);
#else
    snprintf(cpu, len, "c0=%u%%", load[0]);
#endif
}

/* 采一帧指标：CPU 负载、两类堆空闲字节数和当前时刻。 */
static void mon_sample_take(mon_sample_t *s, mon_ctx_t *c)
{
    uint32_t idle[NCORES]; /* 本次采样各核的空闲运行计数 */
    uint32_t total = 0;    /* 本次采样的总运行计数 */

    mon_sample_counters(idle, &total);
    s->have_cpu = mon_calc_load(c, idle, total, s->load);
    mon_update_baseline(c, idle, total);

    s->sram_free = (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    s->psram_free = (int)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    s->now_ms = esp_timer_get_time() / 1000;
    mon_format_cpu(s->cpu, sizeof(s->cpu), s->have_cpu, s->load);
}

/* 任一核负载变化是否达到阈值；本轮没有有效负载时不算变化。 */
static bool mon_cpu_changed(const mon_ctx_t *c, const mon_sample_t *s)
{
    /* 前置条件：本轮没有有效 CPU 负载时，不算变化。 */
    if (!s->have_cpu)
    {
        return false;
    }
    /* 核 0 的变化达到阈值就算变化。 */
    if (abs((int)s->load[0] - (int)c->last_load[0]) >= MON_CPU_PCT)
    {
        return true;
    }
    return abs((int)s->load[1] - (int)c->last_load[1]) >= MON_CPU_PCT;
}

/* SRAM 或 PSRAM 的空闲比例变化是否达到阈值。 */
static bool mon_mem_changed(const mon_ctx_t *c, const mon_sample_t *s)
{
    /* SRAM 基线有效，且空闲比例变化达到阈值。 */
    if (c->last_sram_free > 0 &&
        abs(s->sram_free - c->last_sram_free) * 100 / c->last_sram_free >= MON_MEM_PCT)
    {
        return true;
    }
    /* PSRAM 基线有效，且空闲比例变化达到阈值。 */
    return c->last_psram_free > 0 &&
           abs(s->psram_free - c->last_psram_free) * 100 / c->last_psram_free >= MON_MEM_PCT;
}

/* 距离上次输出是否已经过了稳态心跳周期。 */
static bool mon_heartbeat_due(const mon_ctx_t *c, const mon_sample_t *s)
{
    return s->now_ms - c->last_report_ms >= MON_STEADY_MS;
}

/* 判断这一帧要不要输出：首轮、CPU 变化、内存变化、心跳周期任一成立就输出。 */
static bool mon_should_report(const mon_ctx_t *c, const mon_sample_t *s)
{
    /* 前置条件：还一次都没输出过时，必须输出。 */
    if (!c->report_inited)
    {
        return true;
    }
    return mon_cpu_changed(c, s) || mon_mem_changed(c, s) || mon_heartbeat_due(c, s);
}

/* 记住本帧指标，作为下次比较变化的基线。 */
static void mon_commit_report(mon_ctx_t *c, const mon_sample_t *s)
{
    c->last_report_ms = s->now_ms;
    c->last_load[0] = s->load[0];
    c->last_load[1] = s->load[1];
    c->last_sram_free = s->sram_free;
    c->last_psram_free = s->psram_free;
    c->report_inited = true;
}

/* 输出一帧指标：CPU 负载，以及两类堆的空闲、最小、最大块字节数。 */
static void mon_log_report(const mon_sample_t *s)
{
    joyinside_log_info(TAG, "CPU %s | SRAM free=%d min=%d lrg=%d | PSRAM free=%d min=%d lrg=%d",
                       s->cpu, s->sram_free,
                       (int)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                       (int)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                       s->psram_free,
                       (int)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM),
                       (int)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
}

/**
 * @brief 汇总上一采样周期的各核 CPU 负载及两类堆状态并择机输出。
 *
 * @param[in,out] c 监控上下文，用于更新采样基线并缓存本次输出值。
 * @return 无。
 */
static void mon_report(mon_ctx_t *c)
{
    /* 首轮还没有上一窗口基线，load 不参与比较，初值必须固定为 0。 */
    mon_sample_t s = {0}; /* 本窗口采集到的指标 */

    mon_sample_take(&s, c);

    /* 前置条件：指标没明显变化，也没到心跳周期时，这轮不输出。 */
    if (!mon_should_report(c, &s))
    {
        return;
    }

    mon_commit_report(c, &s);
    mon_log_report(&s);
}

/**
 * @brief 按固定低频周期采集系统负载与堆占用并择机输出。
 *
 * @param[in] arg 指向静态监控上下文 s_mon。
 * @return 无，任务不会返回。
 */
static void mon_task(void *arg)
{
    mon_ctx_t *c = (mon_ctx_t *)arg; /* 当前监控任务使用的服务上下文 */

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
 * @param[in] ctx 指向静态监控上下文，作为监控任务入口参数。
 * @return 任务创建结果。
 */
static esp_err_t svc_monitor_start(void *ctx)
{
    mon_ctx_t *c = (mon_ctx_t *)ctx; /* 监控服务上下文 */
    const app_task_spec_t spec =     /* 监控任务创建参数 */
    {
        .name = "monitor",
        .fn = mon_task,
        .stack_bytes = APP_TASK_STACK_MONITOR,
        .priority = APP_TASK_PRIO_MONITOR,
        .core_id = APP_TASK_CORE_ANY,
        .caps = MALLOC_CAP_SPIRAM, /* 用 PSRAM 做任务栈。 */
    };

    return app_task_create(&spec, c, NULL);
}

/**
 * @brief 获取系统监控服务描述符。
 *
 * @return 系统监控服务描述符。
 */
const app_service_t *svc_monitor_service(void)
{
    return &s_service;
}
