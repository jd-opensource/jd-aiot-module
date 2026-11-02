/* ========================= ai_chat_timer 框架卡 =========================
 * 职责：对话静默超时看门狗，静默到期后结束当前会话。
 *
 *   来源（入口 3）        关键链路（本模块）                            去向（出口 2）
 * ① ai_chat_timer_tick ─► rearm ─────────────────────────────────► 重启静默定时器
 * ② 定时器到期 ─► silence_timer_cb ─► xTaskNotifyGive ─► chat_timer_worker
 * ③ chat_timer_worker ─[US673 还在播放]─► rearm（2 秒后复查）
 *                      ─[已停止播放]──► end_session ──────────────► 上层超时回调
 *
 * [前置条件] 静默定时器与工作任务已由 ai_chat_timer_init 创建
 * 时序：tick 重置窗口 → 到期通知工作任务 → 还在播放就 2 秒后复查 → 停止播放后结束会话
 * 文件职责：ai_chat_timer.c 静默定时器、工作任务与对外设置接口
 * ====================================================================== */

#include "ai_chat_timer.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "joyinside_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"

#include "app_task.h"
#include "app_task_prio.h"

#include "drv_us673.h"
#include "svc_dev_info.h"

/* 对话连续静默的默认秒数。 */
#define AI_CHAT_SILENCE_DEFAULT_SEC 15
/* 云端允许设置的最短静默秒数。 */
#define AI_CHAT_SILENCE_MIN_SEC     1
/* 云端允许设置的最长静默秒数。 */
#define AI_CHAT_SILENCE_MAX_SEC     3600
/* US673 仍在播放回复时推迟会话结束的复查间隔毫秒数。 */
#define AI_CHAT_DRAIN_RECHECK_MS    (2 * 1000)
/* 工作任务使用的栈大小，优先级低于 WS_CLIENT 且不绑定核心。 */
#define AI_CHAT_WORKER_STACK        APP_TASK_STACK_CHAT_TIMER

/* 会话计时模块输出日志时使用的标签。 */
static const char *TAG = "ai_chat_timer";

/* 当前对话连续静默秒数，由本模块唯一维护。 */
static volatile uint16_t s_silence_sec = AI_CHAT_SILENCE_DEFAULT_SEC;
/* 模块持有的单次静默定时器句柄。 */
static esp_timer_handle_t s_timer;
/* 接收定时通知并执行会话结束的工作任务句柄。 */
static TaskHandle_t s_worker;
/* 初始化时注入、会话超时时调用的回调。 */
static ai_chat_timer_timeout_cb_t s_on_timeout;

/* 按指定延迟重新启动单次静默定时器。 */
static void rearm(uint32_t delay_ms)
{
    /* 定时器尚未创建时不能执行停止和重启操作。 */
    if (s_timer == NULL)
    {
        return;
    }

    esp_timer_stop(s_timer);

    /* 保存本次单次定时器启动结果，用于判断是否需要记录告警。 */
    esp_err_t err = esp_timer_start_once(s_timer, (uint64_t)delay_ms * 1000);

    /* 底层未成功启动定时器时记录具体错误，避免误认为已经重新计时。 */
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "timer rearm (%u ms) failed: %s", (unsigned)delay_ms, esp_err_to_name(err));
    }
}

/* 在已注册时调用会话超时回调。 */
static void end_session(void)
{
    /* 已注册超时回调时才通知上层结束当前会话。 */
    if (s_on_timeout != NULL)
    {
        s_on_timeout();
    }
}

/* 静默定时器到期时向工作任务发送通知。 */
static void silence_timer_cb(void *arg)
{
    (void)arg;

    /* 工作任务已经创建时才投递静默到期通知。 */
    if (s_worker != NULL)
    {
        xTaskNotifyGive(s_worker);
    }
}

/* 持续等待静默通知，US673 还在播放时推迟，停止播放后结束会话。 */
static void chat_timer_worker(void *arg)
{
    (void)arg;

    for (;;)
    {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        /* US673 仍在播放回复时不能结束会话：播放轮次是否卡死由播放器自身的无进展
           看门狗判定，其结束播放时会回调 on_reply_finished 重新开启静默窗口。 */
        if (drv_us673_is_playing())
        {
            rearm(AI_CHAT_DRAIN_RECHECK_MS);
        }
        /* US673 已停止播放时，回复已经播完，可以结束当前会话。 */
        else
        {
            end_session();
        }
    }
}

/* 从 Flash 读出静默秒数并限制在支持范围内，其余情况用默认值。 */
static void chat_timer_load_silence_sec(void)
{
    /* 接收 Flash 中保存的静默秒数，四字节整数与旧固件格式一致。 */
    int silence_sec = AI_CHAT_SILENCE_DEFAULT_SEC;

    /* 读到的值处于支持范围时使用该值。 */
    if (dev_info_get(KV_DIALOGUE_SILENCE_SECONDS, (char *)&silence_sec, sizeof(silence_sec)) == ESP_OK &&
        silence_sec >= AI_CHAT_SILENCE_MIN_SEC && silence_sec <= AI_CHAT_SILENCE_MAX_SEC)
    {
        s_silence_sec = (uint16_t)silence_sec;
        return;
    }

    /* Flash 中没有该设置或读到的值越界时使用默认时长。 */
    s_silence_sec = AI_CHAT_SILENCE_DEFAULT_SEC;
}

/* 创建单次静默定时器。 */
static esp_err_t chat_timer_create_timer(void)
{
    /* 描述静默定时器的回调、调度上下文和诊断名称。 */
    const esp_timer_create_args_t args =
    {
        .callback = silence_timer_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "ai_chat",
    };

    esp_err_t err = esp_timer_create(&args, &s_timer);

    /* 静默定时器创建失败时记录底层错误，由调用方回滚。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to create silence timer: %s", esp_err_to_name(err));
    }
    return err;
}

/* 创建等待回复播放结束的工作任务。 */
static esp_err_t chat_timer_create_worker(void)
{
    /* 描述工作任务的入口、栈、优先级、核心和内存能力。 */
    const app_task_spec_t spec =
    {
        .name = "ai_chat_timer",
        .fn = chat_timer_worker,
        .stack_bytes = AI_CHAT_WORKER_STACK,
        .priority = APP_TASK_PRIO_CHAT_TIMER,
        .core_id = APP_TASK_CORE_ANY,
        .caps = MALLOC_CAP_SPIRAM,
    };

    esp_err_t err = app_task_create(&spec, NULL, &s_worker);

    /* 工作任务创建失败时记录底层错误，由调用方回滚。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to create worker task: %s", esp_err_to_name(err));
    }
    return err;
}

/* 创建定时器与工作任务，后一步失败时回滚前一步创建的资源。 */
static esp_err_t chat_timer_create_resources(void)
{
    /* 第 1 步：创建单次静默定时器。 */
    esp_err_t err = chat_timer_create_timer();

    /* 定时器创建失败时撤销已保存的超时回调。 */
    if (err != ESP_OK)
    {
        s_on_timeout = NULL;
        return err;
    }

    /* 第 2 步：创建等待回复播放结束的工作任务。 */
    err = chat_timer_create_worker();

    /* 工作任务创建失败时释放定时器并清除模块保存的资源。 */
    if (err != ESP_OK)
    {
        esp_timer_delete(s_timer);
        s_timer = NULL;
        s_on_timeout = NULL;
        return err;
    }
    return ESP_OK;
}

/**
 * @brief 启动或刷新对话静默窗口。
 * @return 无返回值；底层定时器重启失败时由内部函数记录告警。
 */
void ai_chat_timer_tick(void)
{
    rearm((uint32_t)s_silence_sec * 1000U);
}

/**
 * @brief 设置对话连续静默秒数并写入 Flash。
 * @param[in] seconds 静默秒数，范围 1～3600。
 * @return ESP_OK 表示成功；其他值表示参数错误或写入 Flash 失败。
 */
esp_err_t ai_chat_timer_set_silence_seconds(uint16_t seconds)
{
    /* 静默时长超出支持范围时拒绝修改。 */
    if (seconds < AI_CHAT_SILENCE_MIN_SEC || seconds > AI_CHAT_SILENCE_MAX_SEC)
    {
        return ESP_ERR_INVALID_ARG;
    }

    /* 与既有固件保持兼容的四字节 Flash 值。 */
    int stored_seconds = seconds;

    /* 静默时长写入 Flash 的结果。 */
    esp_err_t err = dev_info_set(KV_DIALOGUE_SILENCE_SECONDS, &stored_seconds, sizeof(stored_seconds));

    /* 写入 Flash 成功后更新内存中的值，下一次 tick 按新值计时。 */
    if (err == ESP_OK)
    {
        s_silence_sec = seconds;
    }
    return err;
}

/**
 * @brief 查询当前对话连续静默秒数。
 * @return 当前静默秒数。
 */
uint16_t ai_chat_timer_get_silence_seconds(void)
{
    return s_silence_sec;
}

/**
 * @brief 停止尚未触发的静默定时器。
 * @return 无返回值；定时器尚未创建时不做任何处理。
 */
void ai_chat_timer_stop(void)
{
    /* 静默定时器已经创建时才执行停止操作。 */
    if (s_timer != NULL)
    {
        esp_timer_stop(s_timer);
    }
}

/**
 * @brief 创建模块私有静默定时器和等待回复播放结束的工作任务。
 * @param[in] on_timeout 会话超时时由工作任务执行的回调，不得为 NULL。
 * @return 创建成功返回 ESP_OK；回调为空返回 ESP_ERR_INVALID_ARG；已经初始化返回
 *         ESP_ERR_INVALID_STATE；资源创建失败返回对应的底层错误码。
 */
esp_err_t ai_chat_timer_init(ai_chat_timer_timeout_cb_t on_timeout)
{
    /* 未提供会话超时回调时无法完成超时处理，拒绝初始化。 */
    if (on_timeout == NULL)
    {
        joyinside_log_err(TAG, "on_timeout is NULL");
        return ESP_ERR_INVALID_ARG;
    }

    /* 工作任务句柄已存在表示模块已经初始化，禁止重复创建资源。 */
    if (s_worker != NULL)
    {
        joyinside_log_err(TAG, "already initialised");
        return ESP_ERR_INVALID_STATE;
    }

    /* 第 1 步：静默时长取 Flash 中的设置，越界或缺失时用默认值。 */
    chat_timer_load_silence_sec();
    s_on_timeout = on_timeout;

    /* 第 2 步：创建定时器与工作任务，失败时由内部回滚已完成的部分。 */
    esp_err_t err = chat_timer_create_resources();
    if (err != ESP_OK)
    {
        return err;
    }

    joyinside_log_info(TAG, "Init 'ai_chat_timer': %u s silence window", (unsigned)s_silence_sec);
    return ESP_OK;
}
