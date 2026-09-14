#include "svc_monitor.h"
#include "app_task.h"
#include "app_task_prio.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"   /* ulTaskGetIdleRunTimeCounterForCore() 声明 */

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "joyinside_log.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define NCORES           configNUMBER_OF_CORES
#define MON_INTERVAL_MS  10000   /* 上报周期，也是 CPU 平均窗口 */
#define MON_STEADY_MS    30000    /* 稳态心跳：指标未变化也定期输出 */
#define MON_CPU_PCT       5      /* 触发立即输出的单核 CPU 百分比变化阈值 */
#define MON_MEM_PCT       5      /* 触发立即输出的堆空闲比例变化阈值 */

static const char *TAG = "monitor";

typedef struct {
    uint32_t     prev_idle_rt[NCORES];  /* 上次采样的各核心空闲运行计数，用于与本次求差算负载 */
    uint32_t     prev_total_rt;         /* 上次采样的总运行计数，与空闲计数同源同宽度 */
    bool         have_prev;             /* 是否已有上一窗口基线；首个周期前 CPU 显示“--” */
    TaskHandle_t task;                  /* 本监控服务任务句柄 */
    /* 稳态下仅在指标明显变化或到达 MON_STEADY_MS 心跳时输出，首次采样必定输出。 */
    int64_t      last_report_ms;        /* 上次输出时刻，单位为 esp_timer 毫秒 */
    unsigned     last_load[NCORES];     /* 上次输出的各核心负载，用于变化门控 */
    int          last_sram_free;        /* 上次输出的内部 RAM 空闲字节数 */
    int          last_psram_free;       /* 上次输出的 PSRAM 空闲字节数 */
    bool         report_inited;         /* 是否已输出过；未输出时首轮强制打印 */
} mon_ctx_t;

static mon_ctx_t s_mon;

/* 功能：采集本窗口末尾的各核心空闲计数与总运行计数，供 CPU 负载换算。
 * 参数：out_idle 输出各核心空闲运行计数（单位微秒，32 位自然回绕）。
 * 参数：out_total 输出总运行计数（与空闲计数同源同宽度，保证同步回绕）。
 * 返回：无。
 * 说明：两者均由官方 API 取得，内部临界区只读取单个计数（微秒级），
 *       不再像 uxTaskGetSystemState 那样把“遍历任务链表 + 逐任务扫栈”整段关中断。 */
static void mon_sample_counters(uint32_t out_idle[], uint32_t *out_total)
{
    for (int core = 0; core < NCORES; core++)
    {
        out_idle[core] = (uint32_t)ulTaskGetIdleRunTimeCounterForCore(core);
    }
    /* 内核运行时间统计配置为 RUN_TIME_STATS_USING_ESP_TIMER，故总计数与空闲计数
       同为 esp_timer 微秒；取低 32 位与空闲计数保持同一回绕周期。 */
    *out_total = (uint32_t)esp_timer_get_time();
}

/* 功能：汇总上一采样周期的各核心 CPU 负载及两类堆状态，首个完整周期前 CPU 显示“--”。
 * 参数：c 监控上下文，读写上次基线并缓存本次输出值。
 * 返回：无。 */
static void mon_report(mon_ctx_t *c)
{
    uint32_t idle[NCORES], total;
    unsigned load0 = 0, load1 = 0;
    bool have_cpu = false;
    mon_sample_counters(idle, &total);
    if (c->have_prev)
    {
        uint32_t d_total = total - c->prev_total_rt;  /* 无符号差值可跨越 32 位计数回绕 */
        if (d_total > 0)
        {
            unsigned load[NCORES];
            for (int core = 0; core < NCORES; core++)
            {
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
    memcpy(c->prev_idle_rt, idle, sizeof(c->prev_idle_rt));
    c->prev_total_rt = total;
    c->have_prev = true;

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

/* 功能：按固定低频周期采集系统负载与堆占用并择机输出。
 * 参数：arg 指向静态监控上下文 s_mon。
 * 返回：无（任务不返回）。 */
static void mon_task(void *arg)
{
    mon_ctx_t *c = (mon_ctx_t *)arg;
    for (;;)
    {
        vTaskDelay(pdMS_TO_TICKS(MON_INTERVAL_MS));
        mon_report(c);
    }
}

/* 功能：初始化监控服务，仅打印周期配置。
 * 参数：ctx 指向静态监控上下文 s_mon；本函数无需读写，仅为满足服务接口签名。
 * 返回：ESP_OK 表示初始化成功。 */
static esp_err_t svc_monitor_init(void *ctx)
{
    (void)ctx;
    joyinside_log_info(TAG, "Init 'svc_monitor': report every %d ms", MON_INTERVAL_MS);
    return ESP_OK;
}

/* 创建使用 PSRAM 栈的低优先级监控任务。 */
static esp_err_t svc_monitor_start(void *ctx)
{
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

/* 获取系统监控服务描述符。 */
const app_service_t *svc_monitor_service(void)
{
    return &s_service;
}
