/*
 * 对话静默超时看门狗。WS 任务调用 tick() 重置 15 秒窗口；到期后定时器
 * 唤醒工作任务，在 US673 排空期间重新调度，并强制结束卡住的会话。
 */

#include "ai_chat_timer.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "joyinside_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"

#include "app_task.h"
#include "app_task_prio.h"

#include "drv_us673.h"

/* 会话计时模块输出日志时使用的标签。 */
static const char *TAG = "ai_chat_timer";

/* 对话连续静默达到该毫秒数后开始收尾。 */
#define AI_CHAT_SILENCE_MS (15 * 1000)
/* 回复仍在播放时再次检查排空状态的间隔毫秒数。 */
#define AI_CHAT_DRAIN_RECHECK_MS (2 * 1000)
/* 非有声书回复允许等待排空的最大检查次数，约对应 30 秒。 */
#define AI_CHAT_MAX_DRAIN_WAITS (15)

/* 收尾工作任务使用的栈大小，优先级低于 WS_CLIENT 且不绑定核心。 */
#define AI_CHAT_WORKER_STACK APP_TASK_STACK_CHAT_TIMER

/* 模块持有的单次静默定时器句柄。 */
static esp_timer_handle_t s_timer;
/* 接收定时通知并执行会话收尾的任务句柄。 */
static TaskHandle_t s_worker;
/* 初始化时注入、会话结束时调用的收尾回调。 */
static ai_chat_timer_timeout_cb_t s_on_timeout;
/* 当前回复排空状态已重复检查的次数。 */
static int s_drain_waits;

/**
 * @brief 按指定延迟重新启动模块的单次静默定时器。
 * @param[in] delay_ms 从当前时刻到再次触发的延迟毫秒数。
 * @return 无返回值；定时器未创建或重启失败时保持静默并记录失败日志。
 */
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

/**
 * @brief 清零回复排空检查次数，并在已注册时调用会话超时收尾回调。
 * @return 无返回值；未注册回调时仅清零计数。
 */
static void end_session(void)
{
  s_drain_waits = 0;

  /* 已注册会话收尾回调时才通知上层结束当前会话。 */
  if (s_on_timeout != NULL)
  {
    s_on_timeout();
  }
}

/**
 * @brief 在静默定时器到期时向专用收尾任务发送通知。
 * @param[in] arg esp_timer 传入的上下文，本回调不使用该参数。
 * @return 无返回值；收尾任务尚未创建时不发送通知。
 */
static void silence_timer_cb(void *arg)
{
  (void)arg;

  /* 收尾任务已经创建时才投递静默到期通知。 */
  if (s_worker != NULL)
  {
    xTaskNotifyGive(s_worker);
  }
}

/**
 * @brief 持续等待静默通知，并根据 US673 播放类型处理排空重检或会话结束。
 * @param[in] arg 创建任务时传入的上下文，本任务不使用该参数。
 * @return 任务永久循环，不返回。
 */
static void chat_timer_worker(void *arg)
{
  (void)arg;

  for (;;)
  {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

    /* US673 仍在播放回复时不能立即结束会话，需要按播放类型决定等待策略。 */
    if (drv_us673_is_playing())
    {
      /* 有声书播放由自身看门机制管理，因此不累计普通回复的强制结束次数。 */
      if (drv_us673_is_book())
      {
        rearm(AI_CHAT_DRAIN_RECHECK_MS);
      }
      /* 当前不是有声书，且递增后的排空检查次数已超过上限时强制结束会话。 */
      else if (++s_drain_waits > AI_CHAT_MAX_DRAIN_WAITS)
      {
        joyinside_log_warn(TAG, "reply not draining after %d rechecks; force-ending session", AI_CHAT_MAX_DRAIN_WAITS);
        end_session();
      }
      /* 当前不是有声书，且排空检查次数仍未超过上限时继续延迟检查。 */
      else
      {
        rearm(AI_CHAT_DRAIN_RECHECK_MS);
      }
    }
    /* US673 已停止播放时，回复已经排空，可以结束当前会话。 */
    else
    {
      end_session();
    }
  }
}

/**
 * @brief 创建模块私有静默定时器和负责排空检查的会话收尾任务。
 * @param[in] on_timeout 会话超时时由工作任务执行的收尾回调，不得为 NULL。
 * @return 创建成功返回 ESP_OK；回调为空返回 ESP_ERR_INVALID_ARG；已经初始化返回
 *         ESP_ERR_INVALID_STATE；资源创建失败返回对应的底层错误码。
 */
esp_err_t ai_chat_timer_init(ai_chat_timer_timeout_cb_t on_timeout)
{
  /* 未提供会话收尾回调时无法完成超时处理，拒绝初始化。 */
  if (on_timeout == NULL)
  {
    joyinside_log_err(TAG, "on_timeout is NULL");
    return ESP_ERR_INVALID_ARG;
  }

  /* 收尾任务句柄已存在表示模块已经初始化，禁止重复创建资源。 */
  if (s_worker != NULL)
  {
    joyinside_log_err(TAG, "already initialised");
    return ESP_ERR_INVALID_STATE;
  }

  s_on_timeout = on_timeout;
  s_drain_waits = 0;

  /* 描述静默定时器的回调、调度上下文和诊断名称。 */
  const esp_timer_create_args_t args =
  {
    .callback = silence_timer_cb,
    .arg = NULL,
    .dispatch_method = ESP_TIMER_TASK,
    .name = "ai_chat",
  };

  /* 保存静默定时器创建结果，并复用于后续任务创建结果检查。 */
  esp_err_t err = esp_timer_create(&args, &s_timer);

  /* 静默定时器创建失败时撤销已保存的回调并返回底层错误。 */
  if (err != ESP_OK)
  {
    joyinside_log_err(TAG, "Failed to create silence timer: %s", esp_err_to_name(err));
    s_on_timeout = NULL;
    return err;
  }

  /* 描述排空检查任务的入口、栈、优先级、核心和内存能力。 */
  const app_task_spec_t spec =
  {
    .name = "ai_chat_timer",
    .fn = chat_timer_worker,
    .stack_bytes = AI_CHAT_WORKER_STACK,
    .priority = APP_TASK_PRIO_CHAT_TIMER,
    .core_id = APP_TASK_CORE_ANY,
    .caps = MALLOC_CAP_SPIRAM,
  };

  err = app_task_create(&spec, NULL, &s_worker);

  /* 收尾任务创建失败时释放定时器并清除模块已保存的资源状态。 */
  if (err != ESP_OK)
  {
    joyinside_log_err(TAG, "Failed to create worker task: %s", esp_err_to_name(err));
    esp_timer_delete(s_timer);
    s_timer = NULL;
    s_on_timeout = NULL;
    return err;
  }

  joyinside_log_info(TAG, "Init 'ai_chat_timer': %d ms silence window", AI_CHAT_SILENCE_MS);
  return ESP_OK;
}

/**
 * @brief 启动或刷新对话静默窗口，并重新开始统计回复排空检查次数。
 * @return 无返回值；底层定时器重启失败时由内部函数记录告警。
 */
void ai_chat_timer_tick(void)
{
  s_drain_waits = 0;
  rearm(AI_CHAT_SILENCE_MS);
}

/**
 * @brief 停止尚未触发的静默定时器，并清零回复排空检查次数。
 * @return 无返回值；定时器尚未创建时仅清零计数。
 */
void ai_chat_timer_stop(void)
{
  /* 静默定时器已经创建时才执行停止操作。 */
  if (s_timer != NULL)
  {
    esp_timer_stop(s_timer);
  }

  s_drain_waits = 0;
}
