#include "ai_offline_keyword.h"

#include <stdint.h>
#include <string.h>

#include "joyinside_log.h"

#include "app_event.h"
#include "ai_ws_client.h"
#include "at_cmd_ids.h"
#include "drv_at_uart.h"
#include "drv_us673.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "svc_dev_info.h"

#define OFFLINE_KEYWORD_MAX_LEN     48
#define OFFLINE_ACTION_TIMEOUT_MS   (10 * 1000)
#define OFFLINE_WORK_STACK_SIZE     4096
#define OFFLINE_WORK_TASK_PRIO      2

/* 日志模块标签。 */
static const char *TAG = "ai_offline_kw";

/* 离线动作的执行目标。 */
typedef enum
{
    OFFLINE_ACTION_TARGET_ESP32,
    OFFLINE_ACTION_TARGET_MCU,
} offline_action_target_t;

/* 离线动作处理函数类型。 */
typedef esp_err_t (*offline_action_handler_t)(void);

/* 离线动作描述。 */
typedef struct
{
    const char *word;                  /* 触发动作的关键词。 */
    offline_action_target_t target;   /* 动作执行目标。 */
    offline_action_handler_t handler; /* ESP32 本地处理函数。 */
} offline_action_desc_t;

/**
 * @brief 提高一级音量。
 *
 * @param 无。
 * @return ESP_OK 成功，其他值表示失败。
 */
static esp_err_t volume_up(void);

/**
 * @brief 降低一级音量。
 *
 * @param 无。
 * @return ESP_OK 成功，其他值表示失败。
 */
static esp_err_t volume_down(void);

/**
 * @brief 将音量设为最大。
 *
 * @param 无。
 * @return ESP_OK 成功，其他值表示失败。
 */
static esp_err_t volume_max(void);

/**
 * @brief 将音量设为最小。
 *
 * @param 无。
 * @return ESP_OK 成功，其他值表示失败。
 */
static esp_err_t volume_min(void);

/* 支持的离线动作表。 */
static const offline_action_desc_t s_actions[] =
{
    {
        "调高音量",
        OFFLINE_ACTION_TARGET_ESP32,
        volume_up
    },
    {
        "调低音量",
        OFFLINE_ACTION_TARGET_ESP32,
        volume_down
    },
    {
        "音量最大",
        OFFLINE_ACTION_TARGET_ESP32,
        volume_max
    },
    {
        "音量最小",
        OFFLINE_ACTION_TARGET_ESP32,
        volume_min
    },
};

/* 离线动作执行结果。 */
typedef struct
{
    bool timeout;     /* 响应是否超时或取消。 */
    bool play_result; /* 是否播放结果提示音。 */
    uint8_t status;   /* MCU 返回的动作状态。 */
} offline_action_result_t;

/* 事件回调与工作任务共享状态，由锁保护。 */
typedef struct
{
    bool local_mode;                          /* 是否处于本地识别模式。 */
    bool offline_window;                      /* 离线识别窗口是否打开。 */
    bool action_matched;                      /* 当前窗口是否匹配过动作。 */
    bool in_flight;                           /* 是否有动作正在执行。 */
    bool pending;                             /* 是否有待执行动作。 */
    bool suppress_result;                     /* 是否抑制当前动作结果提示。 */
    bool response_ready;                      /* 动作响应是否可读取。 */
    portMUX_TYPE lock;                        /* 共享状态临界区锁。 */
    offline_action_result_t response;         /* 最近一次动作响应。 */
    const offline_action_desc_t *pending_action; /* 待执行的最新动作。 */
} offline_keyword_state_t;

/* 离线关键词共享状态。 */
static offline_keyword_state_t s_state =
{
    .lock = portMUX_INITIALIZER_UNLOCKED,
};
/* 工作任务句柄。 */
static TaskHandle_t s_work_task;
/* 静态工作任务控制块。 */
static StaticTask_t s_work_task_storage;
/* 静态工作任务栈。 */
static StackType_t s_work_task_stack[OFFLINE_WORK_STACK_SIZE];

/**
 * @brief 唤醒离线指令工作任务。
 *
 * @param 无。
 * @return 无。
 */
static void notify_worker(void)
{
    /* 当前工作任务句柄快照。 */
    TaskHandle_t task = s_work_task;

    /* 任务已创建时发送通知。 */
    if (task)
    {
        xTaskNotifyGive(task);
    }
}

/**
 * @brief 按长度和内容比较关键词。
 *
 * @param data 待比较的关键词字节。
 * @param len 待比较字节长度。
 * @param word 目标关键词字符串。
 * @return true 完全相同，false 不同。
 */
static bool word_equals(const uint8_t *data, uint16_t len, const char *word)
{
    /* 目标关键词长度。 */
    size_t word_len = strlen(word);

    return len == word_len && memcmp(data, word, word_len) == 0;
}

/**
 * @brief 判断输入是否为配置的唤醒词。
 *
 * @param data 待判断的关键词字节。
 * @param len 待判断字节长度。
 * @return true 是唤醒词，false 不是唤醒词。
 */
static bool is_wake_word(const uint8_t *data, uint16_t len)
{
    return word_equals(data, len, CONFIG_WAKEUP_WORD);
}

/**
 * @brief 查找关键词对应的离线动作。
 *
 * @param data 关键词字节。
 * @param len 关键词字节长度。
 * @return 匹配的动作描述；未匹配时返回 NULL。
 */
static const offline_action_desc_t *find_action(const uint8_t *data, uint16_t len)
{
    /* 遍历动作表的索引。 */
    for (size_t i = 0; i < sizeof(s_actions) / sizeof(s_actions[0]); i++)
    {
        /* 输入长度和内容均匹配当前关键词。 */
        if (word_equals(data, len, s_actions[i].word))
        {
            return &s_actions[i];
        }
    }

    return NULL;
}

/**
 * @brief 将音量限制在有效范围。
 *
 * @param volume 待限制的音量值。
 * @return 限制后的有效音量值。
 */
static int clamp_volume(int volume)
{
    /* 音量低于下限时取零。 */
    if (volume < 0)
    {
        return 0;
    }

    /* 音量高于上限时取最大值。 */
    if (volume > AUDIO_VOLUME_MAX)
    {
        return AUDIO_VOLUME_MAX;
    }

    return volume;
}

/**
 * @brief 设置绝对音量或按步长调整音量。
 *
 * @param value 绝对音量或相对调整量。
 * @param relative true 表示相对调整，false 表示绝对设置。
 * @return ESP_OK 成功，其他值表示读取、保存或发布事件失败。
 */
static esp_err_t set_volume(int value, bool relative)
{
    /* 持久化存储中的音量，缺失时使用默认值。 */
    int stored_volume = AUDIO_VOLUME_DEFAULT;
    /* 设备信息读写及事件发布结果。 */
    esp_err_t err = dev_info_get(KV_DEV_VOL, (char *)&stored_volume,
                                 sizeof(stored_volume));

    /* 读取失败且不是键不存在时终止设置。 */
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND)
    {
        joyinside_log_warn(TAG, "Read volume failed: %s", esp_err_to_name(err));
        return err;
    }

    /* 限制后的当前音量。 */
    int current_volume = clamp_volume(stored_volume);
    /* 根据设置模式计算并限制目标音量。 */
    int target_volume = clamp_volume(relative ? current_volume + value : value);

    /* 存储值与目标值不同时持久化。 */
    if (stored_volume != target_volume)
    {
        err = dev_info_set(KV_DEV_VOL, &target_volume, sizeof(target_volume));

        /* 持久化失败时终止设置。 */
        if (err != ESP_OK)
        {
            joyinside_log_warn(TAG, "Save volume failed: %s", esp_err_to_name(err));
            return err;
        }
    }

    err = app_event_post_data(APP_EVT_VOLUME_CHANGED,
                              &target_volume, sizeof(target_volume));

    /* 音量事件发布失败时返回错误。 */
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "Volume event dropped: %s", esp_err_to_name(err));
        return err;
    }

    joyinside_log_info(TAG, "Offline volume: %d -> %d", current_volume, target_volume);
    return ESP_OK;
}

/**
 * @brief 提高一级音量。
 *
 * @param 无。
 * @return ESP_OK 成功，其他值表示失败。
 */
static esp_err_t volume_up(void)
{
    return set_volume(10, true);
}

/**
 * @brief 降低一级音量。
 *
 * @param 无。
 * @return ESP_OK 成功，其他值表示失败。
 */
static esp_err_t volume_down(void)
{
    return set_volume(-10, true);
}

/**
 * @brief 将音量设为最大。
 *
 * @param 无。
 * @return ESP_OK 成功，其他值表示失败。
 */
static esp_err_t volume_max(void)
{
    return set_volume(AUDIO_VOLUME_MAX, false);
}

/**
 * @brief 将音量设为最小。
 *
 * @param 无。
 * @return ESP_OK 成功，其他值表示失败。
 */
static esp_err_t volume_min(void)
{
    return set_volume(0, false);
}

/**
 * @brief 快照 MCU 动作响应并通知工作任务。
 *
 * @param payload 响应载荷；NULL 表示超时或取消。
 * @param len 响应载荷长度。
 * @param user_data 未使用的回调上下文。
 * @return 无。
 */
static void on_action_response(const uint8_t *payload, uint16_t len, void *user_data)
{
    (void)user_data;
    /* 解析后的动作结果。 */
    offline_action_result_t result =
    {
        .timeout = payload == NULL,
        .status = payload && len == 1 ? payload[0] : UINT8_MAX,
    };

    portENTER_CRITICAL(&s_state.lock);

    /* 当前没有执行中动作时忽略意外响应。 */
    if (!s_state.in_flight)
    {
        portEXIT_CRITICAL(&s_state.lock);
        joyinside_log_warn(TAG, "Unexpected MCU result callback");
        return;
    }

    s_state.response = result;
    s_state.response_ready = true;
    portEXIT_CRITICAL(&s_state.lock);
    notify_worker();
}

/**
 * @brief 原子领取待执行动作并标记处理中。
 *
 * @param action 用于接收待执行动作指针。
 * @return true 成功领取，false 当前无可领取动作。
 */
static bool take_pending_action(const offline_action_desc_t **action)
{
    /* 是否成功领取动作。 */
    bool taken = false;

    portENTER_CRITICAL(&s_state.lock);

    /* 本地模式有效、无执行中动作且存在待执行动作时领取。 */
    if (s_state.local_mode && !s_state.in_flight && s_state.pending)
    {
        *action = s_state.pending_action;
        s_state.pending = false;
        s_state.pending_action = NULL;
        s_state.in_flight = true;
        s_state.suppress_result = false;
        s_state.response_ready = false;
        taken = true;
    }

    portEXIT_CRITICAL(&s_state.lock);
    return taken;
}

/**
 * @brief 将 ESP32 本地动作结果写入共享状态。
 *
 * @param err 本地动作执行结果。
 * @return 无。
 */
static void complete_local_action(esp_err_t err)
{
    portENTER_CRITICAL(&s_state.lock);

    /* 仍有执行中动作时保存成功或失败状态。 */
    if (s_state.in_flight)
    {
        s_state.response = (offline_action_result_t)
        {
            .status = err == ESP_OK ? 1 : 2,
        };
        s_state.response_ready = true;
    }

    portEXIT_CRITICAL(&s_state.lock);
}

/**
 * @brief 清理派发失败的动作状态并唤醒工作任务。
 *
 * @param 无。
 * @return 无。
 */
static void release_failed_action(void)
{
    portENTER_CRITICAL(&s_state.lock);
    s_state.in_flight = false;
    s_state.suppress_result = false;
    s_state.response_ready = false;
    portEXIT_CRITICAL(&s_state.lock);
    notify_worker();
}

/**
 * @brief 原子提取动作结果并释放执行状态。
 *
 * @param result 用于接收动作结果。
 * @return true 已提取结果，false 结果尚未就绪。
 */
static bool take_action_result(offline_action_result_t *result)
{
    /* 动作结果是否已就绪。 */
    bool ready = false;

    portENTER_CRITICAL(&s_state.lock);

    /* 有执行中动作且响应已就绪时提取结果。 */
    if (s_state.in_flight && s_state.response_ready)
    {
        *result = s_state.response;
        result->play_result = s_state.local_mode &&
                              !s_state.suppress_result &&
                              !s_state.pending;
        s_state.in_flight = false;
        s_state.suppress_result = false;
        s_state.response_ready = false;
        ready = true;
    }

    portEXIT_CRITICAL(&s_state.lock);
    return ready;
}

/**
 * @brief 判断当前动作是否仍可离线派发。
 *
 * @param user_data 未使用的守卫上下文。
 * @return true 允许派发，false 取消派发。
 */
static bool can_dispatch_action(void *user_data)
{
    (void)user_data;
    /* 动作是否满足派发条件。 */
    bool allowed;

    portENTER_CRITICAL(&s_state.lock);
    allowed = s_state.local_mode && s_state.in_flight;
    portEXIT_CRITICAL(&s_state.lock);
    allowed = allowed && !ai_ws_client_is_connected();

    /* 本地模式无效、动作不在执行中或云端已连接时取消。 */
    if (!allowed)
    {
        joyinside_log_info(TAG, "Offline action cancelled before dispatch");
    }

    return allowed;
}

/**
 * @brief 将离线动作请求排入 MCU 通道。
 *
 * @param data 动作关键词字节。
 * @param len 动作关键词字节长度。
 * @return true 排队成功，false 排队失败。
 */
static bool send_action(const uint8_t *data, uint16_t len)
{
    /* 发送队列拒绝请求时报告失败。 */
    if (!drv_at_uart_send_guarded(AT_CMD_OFFLINE_KEYWORD_REQ,
                                  AT_CMD_OFFLINE_KEYWORD_RSP,
                                  data, len,
                                  OFFLINE_ACTION_TIMEOUT_MS,
                                  can_dispatch_action,
                                  on_action_response, NULL))
    {
        joyinside_log_warn(TAG, "AT 0x0410 enqueue failed: %.*s",
                           (int)len, (const char *)data);
        return false;
    }

    joyinside_log_info(TAG, "Queued for MCU: %.*s", (int)len, (const char *)data);
    return true;
}

/**
 * @brief 校验动作结果并按需播放反馈。
 *
 * @param result 待处理的动作结果。
 * @return 无。
 */
static void handle_action_result(const offline_action_result_t *result)
{
    /* 请求超时或取消时仅记录警告。 */
    if (result->timeout)
    {
        joyinside_log_warn(TAG, "MCU request timed out or was cancelled");
    }
    /* 响应缺失单字节状态时记录无效响应。 */
    else if (result->status == UINT8_MAX)
    {
        joyinside_log_warn(TAG, "MCU response invalid");
    }
    /* 状态值超出协议范围时记录无效响应。 */
    else if (result->status > 2)
    {
        joyinside_log_warn(TAG, "MCU response invalid: status=%u", result->status);
    }
    /* 禁止提示或云端已连接时不播放结果。 */
    else if (!result->play_result || ai_ws_client_is_connected())
    {
        return;
    }
    /* 动作成功时播放成功提示。 */
    else if (result->status == 1)
    {
        /* 成功提示未能排队时记录警告。 */
        if (!drv_us673_play_prompt("offline_action_success.mp3"))
        {
            joyinside_log_warn(TAG, "Failed to queue offline success prompt");
        }
    }
    /* 动作失败且失败提示未能排队时记录警告。 */
    else if (result->status == 2 &&
             !drv_us673_play_prompt("offline_action_failed.mp3"))
    {
        joyinside_log_warn(TAG, "Failed to queue offline failure prompt");
    }
}

/**
 * @brief 领取、执行离线动作并处理结果。
 *
 * @param arg 未使用的任务参数。
 * @return 无。
 */
static void offline_work_task(void *arg)
{
    (void)arg;
    /* 当前领取的动作。 */
    const offline_action_desc_t *action;
    /* 当前动作的执行结果。 */
    offline_action_result_t result;

    for (;;)
    {
        /* 没有可领取动作时等待通知。 */
        if (!take_pending_action(&action))
        {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }

        /* 云端已连接时释放离线动作。 */
        if (ai_ws_client_is_connected())
        {
            release_failed_action();
            continue;
        }

        /* 动作目标为 ESP32 时在本机执行。 */
        if (action->target == OFFLINE_ACTION_TARGET_ESP32)
        {
            /* 派发条件失效时释放动作。 */
            if (!can_dispatch_action(NULL))
            {
                release_failed_action();
                continue;
            }

            complete_local_action(action->handler ? action->handler() : ESP_ERR_NOT_SUPPORTED);
        }
        /* 动作目标为 MCU 时转发；排队失败则释放动作。 */
        else if (!send_action((const uint8_t *)action->word,
                              (uint16_t)strlen(action->word)))
        {
            release_failed_action();
            continue;
        }

        while (!take_action_result(&result))
        {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        }

        handle_action_result(&result);
        notify_worker();
    }
}

/**
 * @brief 校验并记录最新离线关键词动作。
 *
 * @param evt 离线关键词事件。
 * @param ctx 未使用的订阅上下文。
 * @return 无。
 */
static void on_keyword(const app_event_t *evt, void *ctx)
{
    (void)ctx;
    /* 事件中的关键词数据。 */
    const uint8_t *data = (const uint8_t *)app_event_payload(evt);
    /* 关键词数据长度。 */
    uint16_t len = (uint16_t)evt->len;

    /* 数据为空、长度为零或超过上限时拒绝。 */
    if (!data || len == 0 || len > OFFLINE_KEYWORD_MAX_LEN)
    {
        joyinside_log_warn(TAG, "Offline keyword invalid: len=%u", (unsigned)len);
        return;
    }

    /* 当前识别窗口是否接收关键词。 */
    bool accept_keyword;

    portENTER_CRITICAL(&s_state.lock);
    accept_keyword = s_state.local_mode && s_state.offline_window;
    portEXIT_CRITICAL(&s_state.lock);

    /* 本地窗口未打开或云端已连接时忽略关键词。 */
    if (!accept_keyword || ai_ws_client_is_connected())
    {
        return;
    }

    /* 输入为唤醒词时不作为动作处理。 */
    if (is_wake_word(data, len))
    {
        joyinside_log_info(TAG, "Wake word ignored: %.*s", (int)len, (const char *)data);
        return;
    }

    /* 关键词对应的动作描述。 */
    const offline_action_desc_t *action = find_action(data, len);

    /* 未找到支持的动作时拒绝关键词。 */
    if (!action)
    {
        joyinside_log_warn(TAG, "Unsupported offline keyword: %.*s", (int)len, (const char *)data);
        return;
    }

    /* 动作是否成功写入待处理槽位。 */
    bool queued = false;

    portENTER_CRITICAL(&s_state.lock);

    /* 本地模式与识别窗口仍有效时记录最新动作。 */
    if (s_state.local_mode && s_state.offline_window)
    {
        s_state.action_matched = true;
        s_state.pending_action = action;
        s_state.pending = true;

        /* 已有动作执行中时抑制旧动作结果提示。 */
        if (s_state.in_flight)
        {
            s_state.suppress_result = true;
        }

        queued = true;
    }

    portEXIT_CRITICAL(&s_state.lock);

    /* 临界区内状态失效、未能排队时结束。 */
    if (!queued)
    {
        return;
    }

    joyinside_log_info(TAG, "Latest offline keyword: %s", action->word);
    notify_worker();
}

/**
 * @brief 关闭离线识别窗口并停止麦克风。
 *
 * @param evt 未使用的超时事件。
 * @param ctx 未使用的订阅上下文。
 * @return 无。
 */
static void on_asr_timeout(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;
    /* 当前窗口是否匹配过动作。 */
    bool matched;
    /* 超时时是否仍处于本地模式。 */
    bool local_mode;

    portENTER_CRITICAL(&s_state.lock);

    /* 离线识别窗口已关闭时忽略重复超时。 */
    if (!s_state.offline_window)
    {
        portEXIT_CRITICAL(&s_state.lock);
        return;
    }

    s_state.offline_window = false;
    matched = s_state.action_matched;
    local_mode = s_state.local_mode;
    portEXIT_CRITICAL(&s_state.lock);

    /* 本地模式仍有效且麦克风停止命令排队失败时告警。 */
    if (local_mode && !drv_us673_mic_stop())
    {
        joyinside_log_warn(TAG, "Failed to queue offline MIC stop");
    }

    joyinside_log_info(TAG, "Offline ASR window ended: matched=%d", matched);
}

/**
 * @brief 关闭本地模式并清理待处理动作。
 *
 * @param 无。
 * @return true 需要停止麦克风，false 无需停止。
 */
static bool disable_local_mode(void)
{
    /* 关闭模式前是否需要停止麦克风。 */
    bool stop_mic;

    portENTER_CRITICAL(&s_state.lock);
    stop_mic = s_state.local_mode && s_state.offline_window;
    s_state.local_mode = false;
    s_state.offline_window = false;
    s_state.pending = false;
    s_state.pending_action = NULL;

    /* 有动作执行中时抑制其结果提示。 */
    if (s_state.in_flight)
    {
        s_state.suppress_result = true;
    }

    portEXIT_CRITICAL(&s_state.lock);
    return stop_mic;
}

/**
 * @brief 云端连接后退出本地识别模式。
 *
 * @param evt 未使用的云端连接事件。
 * @param ctx 未使用的订阅上下文。
 * @return 无。
 */
static void on_cloud_connected(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    /* 需要停麦且停止命令排队失败时告警。 */
    if (disable_local_mode() && !drv_us673_mic_stop())
    {
        joyinside_log_warn(TAG, "Failed to queue offline MIC stop");
    }
}

/**
 * @brief 按离线状态打开或关闭本地识别窗口。
 *
 * @param offline true 打开离线识别窗口，false 关闭本地模式。
 * @return 无。
 */
void ai_offline_keyword_on_wake(bool offline)
{
    /* 当前不是离线状态时关闭本地模式。 */
    if (!offline)
    {
        disable_local_mode();
        return;
    }

    portENTER_CRITICAL(&s_state.lock);
    s_state.local_mode = true;
    s_state.offline_window = true;
    s_state.action_matched = false;
    portEXIT_CRITICAL(&s_state.lock);
    joyinside_log_info(TAG, "Offline ASR window opened");
}

/**
 * @brief 初始化离线关键词状态、事件订阅及工作任务。
 *
 * @param 无。
 * @return ESP_OK 成功，其他值表示订阅或任务创建失败。
 */
esp_err_t ai_offline_keyword_init(void)
{
    portENTER_CRITICAL(&s_state.lock);
    s_state.local_mode = false;
    s_state.offline_window = false;
    s_state.action_matched = false;
    s_state.in_flight = false;
    s_state.pending = false;
    s_state.suppress_result = false;
    s_state.response_ready = false;
    s_state.pending_action = NULL;
    portEXIT_CRITICAL(&s_state.lock);

    /* 初始化过程中的错误码。 */
    esp_err_t err = app_event_subscribe(APP_EVT_OFFLINE_KEYWORD, on_keyword, NULL);

    /* 关键词事件订阅失败时直接返回。 */
    if (err != ESP_OK)
    {
        return err;
    }

    err = app_event_subscribe(APP_EVT_OFFLINE_ASR_TIMEOUT, on_asr_timeout, NULL);

    /* 超时事件订阅失败时退订关键词事件。 */
    if (err != ESP_OK)
    {
        goto fail_timeout;
    }

    err = app_event_subscribe(APP_EVT_AI_CLOUD_CONNECTED, on_cloud_connected, NULL);

    /* 云端连接事件订阅失败时逆序退订。 */
    if (err != ESP_OK)
    {
        goto fail_connected;
    }

    s_work_task = xTaskCreateStatic(offline_work_task, "offkw", OFFLINE_WORK_STACK_SIZE,
                                    NULL, OFFLINE_WORK_TASK_PRIO, s_work_task_stack,
                                    &s_work_task_storage);

    /* 工作任务创建失败时逆序退订。 */
    if (!s_work_task)
    {
        err = ESP_ERR_NO_MEM;
        goto fail_task;
    }

    return ESP_OK;

fail_task:
    app_event_unsubscribe(APP_EVT_AI_CLOUD_CONNECTED, on_cloud_connected, NULL);
fail_connected:
    app_event_unsubscribe(APP_EVT_OFFLINE_ASR_TIMEOUT, on_asr_timeout, NULL);
fail_timeout:
    app_event_unsubscribe(APP_EVT_OFFLINE_KEYWORD, on_keyword, NULL);
    return err;
}
