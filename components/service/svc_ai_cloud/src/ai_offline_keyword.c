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

static const char *TAG = "ai_offline_kw";

typedef enum {
    OFFLINE_ACTION_TARGET_ESP32,
    OFFLINE_ACTION_TARGET_MCU,
} offline_action_target_t;

/* 离线动作处理函数类型。 */
typedef esp_err_t (*offline_action_handler_t)(void);

typedef struct {
    const char *word;
    offline_action_target_t target;
    offline_action_handler_t handler;
} offline_action_desc_t;

/* 提高一级音量。 */
static esp_err_t volume_up(void);
/* 降低一级音量。 */
static esp_err_t volume_down(void);
/* 将音量设为最大。 */
static esp_err_t volume_max(void);
/* 将音量设为最小。 */
static esp_err_t volume_min(void);

static const offline_action_desc_t s_actions[] = {
    { "调高音量", OFFLINE_ACTION_TARGET_ESP32, volume_up },
    { "调低音量", OFFLINE_ACTION_TARGET_ESP32, volume_down },
    { "音量最大", OFFLINE_ACTION_TARGET_ESP32, volume_max },
    { "音量最小", OFFLINE_ACTION_TARGET_ESP32, volume_min },
};

typedef struct {
    bool timeout;
    bool play_result;
    uint8_t status;
} offline_action_result_t;

/* 事件回调与工作任务共享状态，由 lock 保护；待执行动作采用最新覆盖，
 * 新动作到达时抑制执行中旧动作的结果提示。 */
typedef struct {
    bool local_mode;
    bool offline_window;
    bool action_matched;
    bool in_flight;
    bool pending;
    bool suppress_result;
    bool response_ready;
    portMUX_TYPE lock;
    offline_action_result_t response;
    const offline_action_desc_t *pending_action;
} offline_keyword_state_t;

static offline_keyword_state_t s_state = {
    .lock = portMUX_INITIALIZER_UNLOCKED,
};
static TaskHandle_t s_work_task;
static StaticTask_t s_work_task_storage;
static StackType_t s_work_task_stack[OFFLINE_WORK_STACK_SIZE];

static void notify_worker(void)
{
    /* 唤醒离线指令工作任务。 */
    TaskHandle_t task = s_work_task;
    if (task) {
        xTaskNotifyGive(task);
    }
}

static bool word_equals(const uint8_t *data, uint16_t len, const char *word)
{
    /* 按长度和内容匹配关键词。 */
    size_t word_len = strlen(word);
    return len == word_len && memcmp(data, word, word_len) == 0;
}

static bool is_wake_word(const uint8_t *data, uint16_t len)
{
    /* 判断是否为配置的唤醒词。 */
    return word_equals(data, len, CONFIG_WAKEUP_WORD);
}

static const offline_action_desc_t *find_action(const uint8_t *data, uint16_t len)
{
    /* 查找关键词对应的离线动作。 */
    for (size_t i = 0; i < sizeof(s_actions) / sizeof(s_actions[0]); i++) {
        if (word_equals(data, len, s_actions[i].word)) {
            return &s_actions[i];
        }
    }
    return NULL;
}

static int clamp_volume(int volume)
{
    /* 将音量限制在有效范围。 */
    if (volume < 0) {
        return 0;
    }
    if (volume > AUDIO_VOLUME_MAX) {
        return AUDIO_VOLUME_MAX;
    }
    return volume;
}

static esp_err_t set_volume(int value, bool relative)
{
    /* 读取并计算目标音量。 */
    int stored_volume = AUDIO_VOLUME_DEFAULT;
    esp_err_t err = dev_info_get(KV_DEV_VOL, (char *)&stored_volume,
                                 sizeof(stored_volume));
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        joyinside_log_warn(TAG, "Read volume failed: %s", esp_err_to_name(err));
        return err;
    }

    int current_volume = clamp_volume(stored_volume);
    int target_volume = clamp_volume(relative ? current_volume + value : value);
    /* 持久化变化并发布音量事件。 */
    if (stored_volume != target_volume) {
        err = dev_info_set(KV_DEV_VOL, &target_volume, sizeof(target_volume));
        if (err != ESP_OK) {
            joyinside_log_warn(TAG, "Save volume failed: %s", esp_err_to_name(err));
            return err;
        }
    }
    err = app_event_post_data(APP_EVT_VOLUME_CHANGED,
                              &target_volume, sizeof(target_volume));
    if (err != ESP_OK) {
        joyinside_log_warn(TAG, "Volume event dropped: %s", esp_err_to_name(err));
        return err;
    }
    joyinside_log_info(TAG, "Offline volume: %d -> %d", current_volume, target_volume);
    return ESP_OK;
}

static esp_err_t volume_up(void)
{
    /* 将音量提高一级。 */
    return set_volume(10, true);
}

static esp_err_t volume_down(void)
{
    /* 将音量降低一级。 */
    return set_volume(-10, true);
}

static esp_err_t volume_max(void)
{
    /* 将音量设为最大。 */
    return set_volume(AUDIO_VOLUME_MAX, false);
}

static esp_err_t volume_min(void)
{
    /* 将音量设为最小。 */
    return set_volume(0, false);
}

/* 运行于 AT RX 任务或 AT TX 超时路径，仅快照结果并通知工作任务。 */
static void on_action_response(const uint8_t *payload, uint16_t len, void *user_data)
{
    /* 解析并快照异步动作响应。 */
    (void)user_data;
    offline_action_result_t result = {
        .timeout = payload == NULL,
        .status = payload && len == 1 ? payload[0] : UINT8_MAX,
    };

    portENTER_CRITICAL(&s_state.lock);
    if (!s_state.in_flight) {
        portEXIT_CRITICAL(&s_state.lock);
        joyinside_log_warn(TAG, "Unexpected MCU result callback");
        return;
    }
    s_state.response = result;
    s_state.response_ready = true;
    portEXIT_CRITICAL(&s_state.lock);
    notify_worker();
}

static bool take_pending_action(const offline_action_desc_t **action)
{
    /* 原子领取待执行动作并标记处理中。 */
    bool taken = false;
    portENTER_CRITICAL(&s_state.lock);
    if (s_state.local_mode && !s_state.in_flight && s_state.pending) {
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

static void complete_local_action(esp_err_t err)
{
    /* 将本地执行结果写入共享状态。 */
    portENTER_CRITICAL(&s_state.lock);
    if (s_state.in_flight) {
        s_state.response = (offline_action_result_t) {
            .status = err == ESP_OK ? 1 : 2,
        };
        s_state.response_ready = true;
    }
    portEXIT_CRITICAL(&s_state.lock);
}

static void release_failed_action(void)
{
    /* 清理失败动作状态并唤醒工作任务。 */
    portENTER_CRITICAL(&s_state.lock);
    s_state.in_flight = false;
    s_state.suppress_result = false;
    s_state.response_ready = false;
    portEXIT_CRITICAL(&s_state.lock);
    notify_worker();
}

static bool take_action_result(offline_action_result_t *result)
{
    /* 原子提取结果并释放执行状态。 */
    bool ready = false;
    portENTER_CRITICAL(&s_state.lock);
    if (s_state.in_flight && s_state.response_ready) {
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

static bool can_dispatch_action(void *user_data)
{
    /* 确认动作仍处于可离线派发状态。 */
    (void)user_data;
    bool allowed;
    portENTER_CRITICAL(&s_state.lock);
    allowed = s_state.local_mode && s_state.in_flight;
    portEXIT_CRITICAL(&s_state.lock);
    allowed = allowed && !ai_ws_client_is_connected();
    if (!allowed) {
        joyinside_log_info(TAG, "Offline action cancelled before dispatch");
    }
    return allowed;
}

static bool send_action(const uint8_t *data, uint16_t len)
{
    /* 将离线动作请求排入 MCU 通道。 */
    if (!drv_at_uart_send_guarded(AT_CMD_OFFLINE_KEYWORD_REQ,
                                  AT_CMD_OFFLINE_KEYWORD_RSP,
                                  data, len,
                                  OFFLINE_ACTION_TIMEOUT_MS,
                                  can_dispatch_action,
                                  on_action_response, NULL)) {
        joyinside_log_warn(TAG, "AT 0x0410 enqueue failed: %.*s",
                           (int)len, (const char *)data);
        return false;
    }
    joyinside_log_info(TAG, "Queued for MCU: %.*s", (int)len, (const char *)data);
    return true;
}

static void handle_action_result(const offline_action_result_t *result)
{
    /* 校验动作结果并按需播放反馈。 */
    if (result->timeout) {
        joyinside_log_warn(TAG, "MCU request timed out or was cancelled");
    } else if (result->status == UINT8_MAX) {
        joyinside_log_warn(TAG, "MCU response invalid");
    } else if (result->status > 2) {
        joyinside_log_warn(TAG, "MCU response invalid: status=%u", result->status);
    } else if (!result->play_result || ai_ws_client_is_connected()) {
        return;
    } else if (result->status == 1) {
        if (!drv_us673_play_prompt("offline_action_success.mp3")) {
            joyinside_log_warn(TAG, "Failed to queue offline success prompt");
        }
    } else if (result->status == 2 &&
               !drv_us673_play_prompt("offline_action_failed.mp3")) {
        joyinside_log_warn(TAG, "Failed to queue offline failure prompt");
    }
}

static void offline_work_task(void *arg)
{
    /* 等待并领取最新离线动作。 */
    (void)arg;
    const offline_action_desc_t *action;
    offline_action_result_t result;

    for (;;) {
        if (!take_pending_action(&action)) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        if (ai_ws_client_is_connected()) {
            release_failed_action();
            continue;
        }
        /* 按动作归属在本机执行或转发 MCU。 */
        if (action->target == OFFLINE_ACTION_TARGET_ESP32) {
            if (!can_dispatch_action(NULL)) {
                release_failed_action();
                continue;
            }
            complete_local_action(action->handler ? action->handler() : ESP_ERR_NOT_SUPPORTED);
        } else if (!send_action((const uint8_t *)action->word,
                                (uint16_t)strlen(action->word))) {
            release_failed_action();
            continue;
        }
        while (!take_action_result(&result)) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        }
        /* 消费结果并继续处理后续动作。 */
        handle_action_result(&result);
        notify_worker();
    }
}

static void on_keyword(const app_event_t *evt, void *ctx)
{
    /* 校验关键词事件载荷。 */
    (void)ctx;
    const uint8_t *data = (const uint8_t *)app_event_payload(evt);
    uint16_t len = (uint16_t)evt->len;

    if (!data || len == 0 || len > OFFLINE_KEYWORD_MAX_LEN) {
        joyinside_log_warn(TAG, "Offline keyword invalid: len=%u", (unsigned)len);
        return;
    }

    bool accept_keyword;
    /* 确认离线识别窗口仍可接收指令。 */
    portENTER_CRITICAL(&s_state.lock);
    accept_keyword = s_state.local_mode && s_state.offline_window;
    portEXIT_CRITICAL(&s_state.lock);
    if (!accept_keyword || ai_ws_client_is_connected()) {
        return;
    }
    if (is_wake_word(data, len)) {
        joyinside_log_info(TAG, "Wake word ignored: %.*s", (int)len, (const char *)data);
        return;
    }
    const offline_action_desc_t *action = find_action(data, len);
    if (!action) {
        joyinside_log_warn(TAG, "Unsupported offline keyword: %.*s", (int)len, (const char *)data);
        return;
    }

    /* 记录最新动作并唤醒工作任务。 */
    bool queued = false;
    portENTER_CRITICAL(&s_state.lock);
    if (s_state.local_mode && s_state.offline_window) {
        s_state.action_matched = true;
        s_state.pending_action = action;
        s_state.pending = true;
        if (s_state.in_flight) {
            s_state.suppress_result = true;
        }
        queued = true;
    }
    portEXIT_CRITICAL(&s_state.lock);
    if (!queued) {
        return;
    }

    joyinside_log_info(TAG, "Latest offline keyword: %s", action->word);
    notify_worker();
}

static void on_asr_timeout(const app_event_t *evt, void *ctx)
{
    /* 关闭离线识别窗口并快照匹配状态。 */
    (void)evt;
    (void)ctx;
    bool matched;
    bool local_mode;
    portENTER_CRITICAL(&s_state.lock);
    if (!s_state.offline_window) {
        portEXIT_CRITICAL(&s_state.lock);
        return;
    }
    s_state.offline_window = false;
    matched = s_state.action_matched;
    local_mode = s_state.local_mode;
    portEXIT_CRITICAL(&s_state.lock);

    /* 停止麦克风并记录窗口结束。 */
    if (local_mode && !drv_us673_mic_stop()) {
        joyinside_log_warn(TAG, "Failed to queue offline MIC stop");
    }
    joyinside_log_info(TAG, "Offline ASR window ended: matched=%d", matched);
}

static bool disable_local_mode(void)
{
    /* 关闭本地模式并清理待处理动作。 */
    bool stop_mic;
    portENTER_CRITICAL(&s_state.lock);
    stop_mic = s_state.local_mode && s_state.offline_window;
    s_state.local_mode = false;
    s_state.offline_window = false;
    s_state.pending = false;
    s_state.pending_action = NULL;
    if (s_state.in_flight) {
        s_state.suppress_result = true;
    }
    portEXIT_CRITICAL(&s_state.lock);
    return stop_mic;
}

static void on_cloud_connected(const app_event_t *evt, void *ctx)
{
    /* 云端连接后退出本地识别模式。 */
    (void)evt;
    (void)ctx;
    if (disable_local_mode() && !drv_us673_mic_stop()) {
        joyinside_log_warn(TAG, "Failed to queue offline MIC stop");
    }
}

void ai_offline_keyword_on_wake(bool offline)
{
    /* 按联网状态切换离线识别窗口。 */
    if (!offline) {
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

esp_err_t ai_offline_keyword_init(void)
{
    /* 重置离线关键词运行状态。 */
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

    /* 订阅离线识别相关事件。 */
    esp_err_t err = app_event_subscribe(APP_EVT_OFFLINE_KEYWORD, on_keyword, NULL);
    if (err != ESP_OK) {
        return err;
    }
    err = app_event_subscribe(APP_EVT_OFFLINE_ASR_TIMEOUT, on_asr_timeout, NULL);
    if (err != ESP_OK) {
        goto fail_timeout;
    }
    err = app_event_subscribe(APP_EVT_AI_CLOUD_CONNECTED, on_cloud_connected, NULL);
    if (err != ESP_OK) {
        goto fail_connected;
    }

    /* 创建工作任务，失败时逆序退订。 */
    s_work_task = xTaskCreateStatic(offline_work_task, "offkw", OFFLINE_WORK_STACK_SIZE,
                                    NULL, OFFLINE_WORK_TASK_PRIO, s_work_task_stack,
                                    &s_work_task_storage);
    if (!s_work_task) {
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
