/* ========================== ai_reconnect 框架卡 ==========================
 * 职责：云端链路断开后按指数退避重新发起连接。
 *
 *   来源（入口 3）                                              去向（出口 1）
 * ① APP_EVT_AI_CLOUD_DISCONNECTED ─► on_cloud_down ─[未抑制且未在等待重连]─► backoff_schedule
 * ② APP_EVT_AI_CLOUD_ERROR        ─► on_cloud_down ────────────────────┘
 * ③ APP_EVT_AI_CLOUD_CONNECTED    ─► on_cloud_connected ─► 取消定时器 + 退避值复位
 * 退避到期 ─► backoff_timer_cb ────────────────────────────────────► APP_EVT_CLOUD_CONNECT
 *
 * [前置条件] 重连未被抑制（ai_reconnect_suppress(false)）；退避定时器已由 ai_reconnect_init 创建
 * 时序：断线 → 2 秒后发连接请求 → 仍失败则 4、8…最多 60 秒 → 连接成功复位到 2 秒
 * 文件职责：ai_reconnect.c 退避定时器、事件处理与对外开关
 * ======================================================================= */

#include "ai_reconnect.h"

#include <stdbool.h>

#include "joyinside_log.h"
#include "esp_timer.h"

#include "app_event.h"

/* 自动重连模块写入日志时使用的标签。 */
static const char *TAG = "ai_reconnect";

/* 首次重连等待时长为 2 秒。 */
#define AI_RECONNECT_BASE_MS (2 * 1000)
/* 连续重连时允许使用的最长等待时长为 60 秒。 */
#define AI_RECONNECT_MAX_MS  (60 * 1000)

/* 指向模块私有的单次退避定时器。 */
static esp_timer_handle_t s_backoff_timer;
/* 保存下一次重连调度所使用的等待毫秒数。 */
static uint32_t s_backoff_ms = AI_RECONNECT_BASE_MS;
/* 标记主动关闭期间是否抑制自动重连。 */
static volatile bool s_suppress;

/* 退避到期时向事件总线发布云端连接请求。 */
static void backoff_timer_cb(void *arg)
{
    (void)arg;
    app_event_post(APP_EVT_CLOUD_CONNECT);
}

/* 停止当前待执行的退避定时器。 */
static void backoff_cancel(void)
{
    /* 退避定时器已经创建时才可请求停止。 */
    if (s_backoff_timer != NULL)
    {
        esp_timer_stop(s_backoff_timer);
    }
}

/* 使用当前退避值调度一次重连，并将下一次退避值按上限倍增。 */
static void backoff_schedule(void)
{
    /* 退避定时器尚未创建时无法调度重连。 */
    if (s_backoff_timer == NULL)
    {
        return;
    }

    esp_timer_stop(s_backoff_timer);

    /* 保存本次单次定时器启动操作的结果。 */
    esp_err_t err = esp_timer_start_once(s_backoff_timer, (uint64_t)s_backoff_ms * 1000);

    /* 单次定时器启动失败时保留当前退避值并放弃本次调度。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "backoff start failed: %s", esp_err_to_name(err));
        return;
    }

    joyinside_log_warn(TAG, "AI cloud down; reconnect in %u ms", (unsigned)s_backoff_ms);
    s_backoff_ms *= 2;

    /* 倍增后的等待时长超过最大值时将其限制为 60 秒。 */
    if (s_backoff_ms > AI_RECONNECT_MAX_MS)
    {
        s_backoff_ms = AI_RECONNECT_MAX_MS;
    }
}

/* 云端断开或错误时，在未抑制且尚未安排重连的情况下安排一次重连。 */
static void on_cloud_down(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    /* 主动关闭已启用重连抑制时忽略本次断线或错误事件。 */
    if (s_suppress)
    {
        joyinside_log_warn(TAG, "AI cloud down but reconnect suppressed (deliberate close)");
        return;
    }

    /* 定时器已经创建且当前处于活动状态时，说明重复断线事件无需再次调度。 */
    if (s_backoff_timer != NULL && esp_timer_is_active(s_backoff_timer))
    {
        return;
    }

    backoff_schedule();
}

/* 云端连接成功时取消待执行重连并恢复初始退避值。 */
static void on_cloud_connected(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    backoff_cancel();
    s_backoff_ms = AI_RECONNECT_BASE_MS;
}

/**
 * @brief 设置自动重连抑制状态，并在进入抑制状态时取消待执行重连。
 * @param[in] suppress true 表示抑制自动重连，false 表示恢复自动重连。
 * @return 无返回值。
 */
void ai_reconnect_suppress(bool suppress)
{
    s_suppress = suppress;

    /* 进入抑制状态时取消已经调度但尚未执行的重连。 */
    if (suppress)
    {
        backoff_cancel();
    }
}

/**
 * @brief 查询退避定时器是否已经调度了重连。
 * @return 定时器已创建且处于活动状态时返回 true，否则返回 false。
 */
bool ai_reconnect_is_pending(void)
{
    return s_backoff_timer != NULL && esp_timer_is_active(s_backoff_timer);
}

/* 创建单次退避定时器。 */
static esp_err_t reconnect_create_timer(void)
{
    /* 定义单次退避定时器的回调、上下文、派发任务和诊断名称。 */
    const esp_timer_create_args_t args =
    {
        .callback = backoff_timer_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "ai_reconn",
    };

    esp_err_t err = esp_timer_create(&args, &s_backoff_timer);

    /* 定时器创建返回非成功码时无法初始化自动重连。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to create backoff timer: %s", esp_err_to_name(err));
    }
    return err;
}

/* 按断线、错误、连接成功的顺序订阅云端链路事件。 */
static esp_err_t reconnect_subscribe_events(void)
{
    esp_err_t err = app_event_subscribe(APP_EVT_AI_CLOUD_DISCONNECTED, on_cloud_down, NULL);

    /* 订阅云端断开事件失败时停止后续订阅。 */
    if (err != ESP_OK)
    {
        return err;
    }

    err = app_event_subscribe(APP_EVT_AI_CLOUD_ERROR, on_cloud_down, NULL);

    /* 订阅云端错误事件失败时停止后续订阅。 */
    if (err != ESP_OK)
    {
        return err;
    }

    /* 订阅云端连接成功事件，结果由调用方处理。 */
    return app_event_subscribe(APP_EVT_AI_CLOUD_CONNECTED, on_cloud_connected, NULL);
}

/**
 * @brief 创建单次退避定时器并订阅云端断开、错误和连接成功事件。
 * @return 初始化成功时返回 ESP_OK；定时器创建或事件订阅失败时返回对应错误码。
 */
esp_err_t ai_reconnect_init(void)
{
    /* 第 1 步：创建单次退避定时器。 */
    esp_err_t err = reconnect_create_timer();

    /* 定时器创建失败时无法继续初始化自动重连。 */
    if (err != ESP_OK)
    {
        return err;
    }

    /* 第 2 步：按断线、错误、连接成功的顺序订阅链路事件。 */
    err = reconnect_subscribe_events();

    /* 订阅失败时记录原因并删除已经创建的定时器。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to subscribe AI cloud link-state topic: %s", esp_err_to_name(err));
        esp_timer_delete(s_backoff_timer);
        s_backoff_timer = NULL;
        return err;
    }

    joyinside_log_info(TAG,
                       "Init 'ai_reconnect': backoff %d..%d ms",
                       AI_RECONNECT_BASE_MS,
                       AI_RECONNECT_MAX_MS);
    return ESP_OK;
}
