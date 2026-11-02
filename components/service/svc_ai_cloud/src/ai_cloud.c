#include "ai_cloud.h"

#include <stdbool.h>

#include "joyinside_log.h"
#include "joyinside_time.h"

#include "app_event.h"
#include "app_task.h"
#include "app_task_prio.h"
#include "app_system.h"
#include "at_uart_service.h"
#include "ai_auth.h"
#include "ai_ws_client.h"
#include "ai_session.h"
#include "ai_outbound.h"
#include "ai_uplink.h"
#include "ai_chat_timer.h"
#include "ai_reconnect.h"
#include "ai_dialogue.h"
#include "ai_offline_keyword.h"
#include "drv_us673.h"
#include "ai_book.h"

/* 语音闹钟等待云连接的最长时间。 */
#define AI_SPEAK_CONNECT_TIMEOUT_MS 10000
/* 语音闹钟轮询云连接状态的间隔。 */
#define AI_SPEAK_CONNECT_POLL_MS 100

/* 日志模块标签，用于标识 AI 云服务输出。 */
static const char *TAG = "ai_cloud";

/* AI 云连接控制状态。 */
static struct
{
    volatile bool connecting;     /* 连接任务尚未收尾标志。 */
    volatile bool suspended;      /* 声学测试暂停云链路标志。 */
    volatile bool resume_pending; /* 连接任务退出后待恢复标志。 */
    portMUX_TYPE mux;             /* 连接状态读写保护锁。 */
} s_connect =
{
    .mux = portMUX_INITIALIZER_UNLOCKED,
};

/**
 * @brief 投递云连接事件并有限重试。
 *
 * @return ESP_OK 表示投递成功，其他错误码表示三次投递均失败。
 */
static esp_err_t post_cloud_connect(void)
{
    esp_err_t err = ESP_FAIL; /* 最近一次事件投递结果。 */
    int attempt = 0;          /* 当前事件投递重试序号。 */

    /* 最多重试三次，避免事件队列短暂满时立即丢失恢复请求。 */
    for (attempt = 0; attempt < 3; attempt++)
    {
        err = app_event_post(APP_EVT_CLOUD_CONNECT);

        /* err 为 ESP_OK 表示事件已成功进入队列。 */
        /* 事件投递结果为 ESP_OK 时立即返回成功。 */
        if (err == ESP_OK)
        {
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return err;
}

/* 离线关键词模块是否已成功初始化。 */
static bool s_offline_keyword_ready;
/* 当前离线期间是否已播放过网络失败提示。 */
static bool s_offline_failure_announced;

/**
 * @brief 配置设备身份并建立 AI 云连接。
 *
 * @param[in] arg 未使用的任务上下文。
 * @return 无返回值，任务结束时自行删除。
 */
static void connect_task(void *arg)
{
    (void)arg;

    /* 设备身份配置失败时上报云错误并结束连接任务。 */
    /* 设备身份配置失败时上报云错误并结束连接任务。 */
    if (ai_auth_ensure_botid() != ESP_OK)
    {
        joyinside_log_err(TAG, "botid provisioning failed; AI cloud connect aborted");
        app_event_post(APP_EVT_AI_CLOUD_ERROR);
        goto done;
    }

    /* suspended 为真表示声学测试已暂停链路；OTA 运行表示升级期间禁止建链。 */
    /* 云链路已暂停，或 US673 正在 OTA 时禁止继续当前云业务。 */
    if (s_connect.suspended || drv_us673_is_ota_running())
    {
        goto done;
    }
    /* WebSocket 建链失败时上报云错误并结束连接任务。 */
    /* WebSocket 建链失败时上报云错误并结束连接任务。 */
    if (ai_ws_client_connect() != ESP_OK)
    {
        joyinside_log_err(TAG, "AI cloud WebSocket connect failed");
        app_event_post(APP_EVT_AI_CLOUD_ERROR);
        goto done;
    }
    /* WS 事件处理器统一发布连接、断开和错误事件。 */

done:
    ;
    /* 连接任务是 connecting 的收尾者；在同一临界区决定是否消费待恢复请求，
       防止恢复线程与退出中的连接任务各自再创建一条连接链路。 */
    bool reconnect = false; /* 退出后是否补投连接事件。 */

    taskENTER_CRITICAL(&s_connect.mux);
    s_connect.connecting = false;

    /* resume_pending 表示存在恢复请求，且 suspended 为假表示当前允许恢复。 */
    /* 存在待恢复请求，且当前未暂停云链路时补投连接。 */
    if (s_connect.resume_pending && !s_connect.suspended)
    {
        s_connect.resume_pending = false;
        reconnect = true;
    }
    taskEXIT_CRITICAL(&s_connect.mux);

    /* reconnect 表示需要补投，且补投失败时重新锁存恢复请求。 */
    /* 已决定补投连接，且事件投递失败时重新锁存恢复请求。 */
    if (reconnect && post_cloud_connect() != ESP_OK)
    {
        taskENTER_CRITICAL(&s_connect.mux);
        s_connect.resume_pending = true;
        taskEXIT_CRITICAL(&s_connect.mux);
    }
    vTaskDelete(NULL);
}

/**
 * @brief 校验连接前置条件并创建云连接任务。
 *
 * @param[in] evt 未使用的云连接事件。
 * @param[in] ctx 未使用的订阅上下文。
 * @return 无返回值。
 */
static void on_cloud_connect(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    /* US673 正在升级时不能启动云连接。 */
    /* US673 正在 OTA 时禁止创建云连接任务。 */
    if (drv_us673_is_ota_running())
    {
        return;
    }

    /* AI WebSocket 已连接或正在连接时不重复启动。 */
    /* WebSocket 已连接或正在连接时忽略重复建链请求。 */
    if (ai_ws_client_is_active())
    {
        joyinside_log_warn(TAG, "AI cloud connect ignored: already connected/connecting");
        return;
    }

    /* 系统时间无效时 TLS 连接无法可靠校验证书。 */
    /* 系统时间无效时无法可靠校验 TLS 证书，暂不建链。 */
    if (!joyinside_time_is_valid())
    {
        joyinside_log_warn(TAG, "System time invalid, waiting for time sync");
        return;
    }

    /* 与 suspend 使用同一把锁完成最终复核和任务认领，消除检查后才进入暂停的窗口。 */
    bool suspended = false;  /* 临界区内截取的暂停状态。 */
    bool connecting = false; /* 临界区内截取的连接任务状态。 */

    taskENTER_CRITICAL(&s_connect.mux);
    suspended = s_connect.suspended;
    connecting = s_connect.connecting;

    /* suspended 为假表示允许建链；connecting 为假表示当前没有连接任务。 */
    /* 云链路未暂停，且没有连接任务运行时认领建链权。 */
    if (!suspended && !connecting)
    {
        s_connect.connecting = true;
    }
    taskEXIT_CRITICAL(&s_connect.mux);

    /* suspended 为真表示声学测试已抑制新连接。 */
    /* 临界区快照显示云链路已暂停时放弃本次建链。 */
    if (suspended)
    {
        return;
    }

    /* connecting 为真表示已有连接任务持有建链权。 */
    /* 已有连接任务持有建链权时忽略重复请求。 */
    if (connecting)
    {
        joyinside_log_warn(TAG, "AI cloud connect ignored: already connected/connecting");
        return;
    }

    /* 使用固定任务规格创建 WebSocket 连接任务。 */
    const app_task_spec_t spec =
    {
        .name = "ai_ws_conn",
        .fn = connect_task,
        .stack_bytes = APP_TASK_STACK_WS_CONNECT,
        .priority = APP_TASK_PRIO_WS_CLIENT,
        .core_id = APP_TASK_CORE_ANY,
        .caps = 0,
    };
    /* 创建失败表示连接任务未取得执行资源。 */
    /* 连接任务创建失败时释放建链权并保留恢复请求。 */
    if (app_task_create(&spec, NULL, NULL) != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to spawn AI cloud connect task");
        /* 创建失败时释放 claim 并保留恢复请求，使后续 resume(false) 不会幂等早退。 */
        taskENTER_CRITICAL(&s_connect.mux);
        s_connect.connecting = false;
        s_connect.resume_pending = true;
        taskEXIT_CRITICAL(&s_connect.mux);
    }
}

/**
 * @brief 处理近场唤醒仲裁胜出事件并启动对应对话流程。
 *
 * @param[in] evt 未使用的近场唤醒事件。
 * @param[in] ctx 未使用的订阅上下文。
 * @return 无返回值。
 *
 * 先按固定顺序重置播放器通道，再根据连接和会话状态选择提示音；
 * svc_near_wake 负责过滤原始 US673 唤醒。
 */
static void on_near_wake_win(const app_event_t *evt, void *ctx)
{
    /* 先处理 OTA 期间的唤醒。 */
    (void)evt;
    (void)ctx;

    /* suspended 为真表示声学测试已暂停链路；OTA 运行表示升级期间禁止处理唤醒。 */
    /* 云链路已暂停，或 US673 正在 OTA 时禁止继续当前云业务。 */
    if (s_connect.suspended || drv_us673_is_ota_running())
    {
        drv_us673_wake_acknowledge();
        return;
    }

    /* 重置播放器前先处理中断，确保环形缓冲仍可保存续播断点。 */
    ai_book_on_wake();

    /* 清空上行、播放通道及半双工阻塞，并使在途云端重置失效。 */
    drv_us673_encode_reset();
    drv_us673_play_reset();
    drv_us673_reset_owner();
    drv_us673_uplink_block_clear();

    bool offline = !ai_ws_client_is_connected(); /* 当前 WebSocket 是否离线。 */
    /* 离线关键词模块可用时，将本次唤醒交给本地识别模块。 */
    /* 离线关键词模块可用时将本次唤醒交给本地识别。 */
    if (s_offline_keyword_ready)
    {
        ai_offline_keyword_on_wake(offline);
        /* WebSocket 未连接时关闭云会话并进入离线提示流程。 */
        /* WebSocket 未连接时执行离线唤醒处理。 */
        if (offline)
        {
            drv_us673_set_chat_active(false);
            ai_session_clear_ready();
            ai_dialogue_set_active(false);
            ai_chat_timer_stop();
            /* 本次离线尚未提示失败时播放网络异常提示。 */
            /* 本次离线尚未提示网络失败时播放一次失败提示。 */
            if (!s_offline_failure_announced)
            {
                s_offline_failure_announced = true;
                drv_us673_play_prompt("wifi_connect_failed.mp3");
            }
            /* 已提示过网络异常时改播常规唤醒提示。 */
            /* 本次离线已提示过网络失败时播放常规唤醒提示。 */
            else
            {
                drv_us673_play_prompt("I_comeon.mp3");
            }
            return;
        }
    }
    /* WebSocket 离线且本地关键词模块不可用时执行降级提示。 */
    /* WebSocket 未连接时执行离线唤醒处理。 */
    if (offline)
    {
        /* 本次离线尚未提示失败时播放一次网络异常提示。 */
        /* 本次离线尚未提示网络失败时播放一次失败提示。 */
        if (!s_offline_failure_announced)
        {
            s_offline_failure_announced = true;
            drv_us673_play_prompt("wifi_connect_failed.mp3");
        }
        drv_us673_set_chat_active(false);
        return;
    }

    drv_us673_set_chat_active(true);
    /* 已有活动会话时将唤醒解释为用户打断。 */
    /* 当前已有活动会话时按会话内事件处理。 */
    if (ai_dialogue_is_active())
    {
        /* 会话中唤醒：先丢弃被中断轮次迟到的云音频与字幕，再通知智能体用户打断并播放提示音。 */
        ai_session_set_interrupt_muted(true);
        ai_outbound_send_interrupt();
        drv_us673_play_prompt("I_here2.mp3");
    }
    /* 当前没有活动会话时在热连接上开启新轮次。 */
    else
    {
        /* 开轮只换 MID 和本地状态，配置更新由建连/重连路径各发一次。 */
        ai_session_begin_round();
        ai_outbound_mid_rotate();
        /* 就绪门未打开（回执丢失或刚重连），或上次配置缺 MCP 凭据时补发一次。 */
        if (!ai_session_is_chat_ready() || ai_outbound_config_missing_mcp())
        {
            ai_outbound_config_send();
        }
        ai_dialogue_set_active(true);
        drv_us673_play_prompt("I_comeon.mp3");
    }
    ai_chat_timer_tick();
}

/**
 * @brief 处理云链路建立事件并发送连接级配置更新。
 *
 * @param[in] evt 未使用的云连接成功事件。
 * @param[in] ctx 未使用的订阅上下文。
 * @return 无返回值。
 */
static void on_ai_cloud_connected(const app_event_t *evt, void *ctx)
{
    /* 连接成功后重置离线提示并重发配置更新。 */
    (void)evt;
    (void)ctx;
    /* suspended 为真表示链路已暂停；OTA 运行表示升级期间禁止恢复会话。 */
    /* 云链路已暂停，或 US673 正在 OTA 时禁止继续当前云业务。 */
    if (s_connect.suspended || drv_us673_is_ota_running())
    {
        return;
    }
    /* 云端恢复后，下一次离线允许重新提示网络失败。 */
    s_offline_failure_announced = false;
    ai_session_clear_ready();
    /* 每条 WS 连接只发一次配置更新：先轮转 MID，再发送并等回执开门。 */
    ai_outbound_mid_rotate();
    ai_outbound_config_send();
}

/**
 * @brief 处理会话静默超时并收口当前对话。
 *
 * @return 无返回值。
 *
 * 运行于 chat-timer 工作任务；仅在 US673 停止播放、回复排空后进入。
 */
static void on_chat_timeout(void)
{
    /* suspended 为真表示会话已收口；OTA 运行表示升级期间忽略旧超时。 */
    /* 云链路已暂停，或 US673 正在 OTA 时禁止继续当前云业务。 */
    if (s_connect.suspended || drv_us673_is_ota_running())
    {
        return;
    }
    /* 当前没有活动对话轮次时忽略静默超时：独立 TTS（如云端语音闹钟）播完后
       不应再收尾会话、播放 voice_exit，也不应向云端发送 CLIENT_INTERRUPT。 */
    if (!ai_dialogue_is_active())
    {
        joyinside_log_info(TAG, "chat timeout ignored: no active dialogue");
        return;
    }
    /* 走统一收尾漏斗:停上行、通知云端、清本地状态、发 WRITE_DIALOGUE_STATUS(OVER)。 */
    /* 存在有声书续播请求时结束会话后恢复断点播放。 */
    if (ai_book_has_resume_pending())
    {
        /* 无内容轮打断了有声书:从断点续播,不走 voice_exit 收尾(end_session 保留续播上下文)。 */
        ai_dialogue_end_session(true);
        ai_book_resume();
    }
    /* 没有有声书续播请求时结束会话并播放退出提示。 */
    else
    {
        ai_dialogue_end_session(true);
        /* 收尾后异步播退出提示音；即使 end_session 的 play_reset 不执行操作也能播。 */
        drv_us673_play_prompt("voice_exit.mp3");
    }
    joyinside_log_info(TAG, "AI dialog session timed out; ended");
}

/**
 * @brief 处理云端回复播放完成事件并刷新静默窗口。
 *
 * @param[in] evt 未使用的回复播放完成事件。
 * @param[in] ctx 未使用的订阅上下文。
 * @return 无返回值。
 */
static void on_reply_finished(const app_event_t *evt, void *ctx)
{
    /* 处理回复播放完成并刷新静默窗口。 */
    (void)evt;
    (void)ctx;

    /* suspended 为真表示会话已收口；OTA 运行表示升级期间忽略迟到的播放事件。 */
    /* 云链路已暂停，或 US673 正在 OTA 时禁止继续当前云业务。 */
    if (s_connect.suspended || drv_us673_is_ota_running())
    {
        return;
    }
    ai_book_on_reply_finished();

    /* 回复播放完成即活动边界，重新开启 15 秒静默窗口。 */
    ai_chat_timer_tick();
}

/**
 * @brief 处理 US673 重启事件并恢复有声书状态。
 *
 * @param[in] evt 未使用的 US673 重启事件。
 * @param[in] ctx 未使用的订阅上下文。
 * @return 无返回值。
 */
static void on_us673_restarted(const app_event_t *evt, void *ctx)
{
    /* US673 重启后恢复有声书状态。 */
    (void)evt;
    (void)ctx;
    /* suspended 为真表示声学测试负责恢复；OTA 运行表示升级流程负责恢复。 */
    /* 云链路已暂停，或 US673 正在 OTA 时禁止继续当前云业务。 */
    if (s_connect.suspended || drv_us673_is_ota_running())
    {
        return;
    }
    ai_book_on_us673_restart();
}

/**
 * @brief 处理 OTA 开始事件并关闭语音链路。
 *
 * @param[in] evt 未使用的 OTA 开始事件。
 * @param[in] ctx 未使用的订阅上下文。
 * @return 无返回值。
 */
static void on_ota_start(const app_event_t *evt, void *ctx)
{
    /* OTA 开始时静默语音链路并停止业务。 */
    (void)evt;
    (void)ctx;
    /* OTA 尚未进入运行态且驱动启动静默失败时记录错误。 */
    /* US673 尚未处于 OTA 状态，且启动 OTA 静默失败时记录错误。 */
    if (!drv_us673_is_ota_running() && drv_us673_ota_begin() != ESP_OK)
    {
        joyinside_log_err(TAG, "OTA voice quiesce failed");
    }
    ai_offline_keyword_on_wake(false);
    ai_reconnect_suppress(true);
    ai_dialogue_end_session(false);
    ai_book_stop();
}

/**
 * @brief 处理 MCU OTA 结束事件并恢复语音链路。
 *
 * @param[in] evt 未使用的 MCU OTA 结束事件。
 * @param[in] ctx 未使用的订阅上下文。
 * @return 无返回值。
 */
static void on_mcu_ota_end(const app_event_t *evt, void *ctx)
{
    /* MCU OTA 结束后恢复语音并请求重连。 */
    (void)evt;
    (void)ctx;
    drv_us673_ota_resume();
    ai_reconnect_suppress(false);
    app_event_post(APP_EVT_CLOUD_CONNECT);
}

/**
 * @brief 在恢复出厂前停止内容生产并关闭云链路。
 *
 * @return 无返回值。
 * @note 不调用 end_session，重启前无需发送会话退出状态。
 */
static void on_reset_teardown(void)
{
    /* 停止内容生产并关闭云端链路，为恢复出厂让出播放通道。 */
    ai_book_stop();              /* 取消下载并清除续播上下文 */
    drv_us673_reset_owner();     /* 在 reset.mp3 入队前废弃旧有声书所有者 */
    ai_reconnect_suppress(true); /* 主动关闭时禁止自动重连 */
    (void)ai_ws_client_disconnect();
    joyinside_log_info(TAG, "AI cloud torn down for factory reset");
}

/**
 * @brief 初始化 AI 云服务依赖并订阅业务事件。
 *
 * @param[in] ctx 服务注册时传入的订阅上下文。
 * @return ESP_OK 表示初始化成功，其他错误码表示对应步骤失败。
 */
static esp_err_t ai_cloud_init(void *ctx)
{
    /* 依次初始化云端会话、上行和定时组件。 */
    esp_err_t err = app_event_subscribe(APP_EVT_CLOUD_CONNECT, on_cloud_connect, ctx); /* 当前初始化或订阅步骤结果。 */
    /* 云连接事件订阅失败时返回订阅错误。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_CLOUD_CONNECT: %s", esp_err_to_name(err));
        return err;
    }

    err = ai_session_init();
    /* 会话模块初始化失败时返回初始化错误。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "ai_session_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = ai_uplink_init();
    /* 上行模块初始化失败时返回初始化错误。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "ai_uplink_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = ai_chat_timer_init(on_chat_timeout);
    /* 对话计时器初始化失败时返回初始化错误。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "ai_chat_timer_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = ai_offline_keyword_init();
    /* 离线关键词模块初始化失败时保留旧离线唤醒路径。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "ai_offline_keyword_init failed, using legacy offline wake: %s", esp_err_to_name(err));
    }
    /* 离线关键词模块初始化成功时标记模块可用。 */
    else
    {
        s_offline_keyword_ready = true;
    }

    err = ai_reconnect_init();
    /* 重连模块初始化失败时返回初始化错误。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "ai_reconnect_init failed: %s", esp_err_to_name(err));
        return err;
    }

    /* 订阅唤醒及云端、播放、OTA 状态事件。 */
    err = app_event_subscribe(APP_EVT_NEAR_WAKE_WIN, on_near_wake_win, ctx);
    /* 唤醒事件订阅失败时返回订阅错误。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_WAKEUP: %s", esp_err_to_name(err));
        return err;
    }

    err = app_event_subscribe(APP_EVT_AI_CLOUD_CONNECTED, on_ai_cloud_connected, ctx);
    /* 云连接成功事件订阅失败时返回订阅错误。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_AI_CLOUD_CONNECTED: %s", esp_err_to_name(err));
        return err;
    }

    err = app_event_subscribe(APP_EVT_AI_REPLY_FINISHED, on_reply_finished, ctx);
    /* 回复播放完成事件订阅失败时返回订阅错误。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_AI_REPLY_FINISHED: %s", esp_err_to_name(err));
        return err;
    }

    err = app_event_subscribe(APP_EVT_US673_RESTARTED, on_us673_restarted, ctx);
    /* US673 重启事件订阅失败时返回订阅错误。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_US673_RESTARTED: %s", esp_err_to_name(err));
        return err;
    }

    err = app_event_subscribe(APP_EVT_OTA_START, on_ota_start, ctx);
    /* OTA 开始事件订阅失败时返回订阅错误。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_OTA_START: %s", esp_err_to_name(err));
        return err;
    }
    err = app_event_subscribe(APP_EVT_MCU_OTA_END, on_mcu_ota_end, ctx);
    /* MCU OTA 结束事件订阅失败时返回订阅错误。 */
    if (err != ESP_OK)
    {
        return err;
    }

    /* 将入站对话命令交给本服务处理。 */
    ai_dialogue_init(); /* 接收帧前从 Flash 读取 TTS/ASR 字幕转发开关 */
    svc_at_uart_set_dialogue_handler(ai_dialogue_on_at_frame, NULL);

    /* 注入恢复出厂收尾钩子，确保提示音前停止内容生产。 */
    app_system_set_reset_teardown(on_reset_teardown);

    joyinside_log_info(TAG, "Init 'ai_cloud': auth + WebSocket + session/uplink/timer/reconnect wired");
    return ESP_OK;
}

/**
 * @brief 暂停或恢复 AI 云链路及依赖唤醒的对话业务。
 *
 * @param[in] suspended true 表示暂停链路，false 表示恢复链路。
 * @return ESP_OK 表示状态切换成功，ESP_ERR_TIMEOUT 表示连接任务未及时退出，其他错误码表示链路操作失败。
 */
esp_err_t ai_cloud_set_suspended(bool suspended)
{
    bool unchanged = false;  /* 目标状态是否与当前暂停状态相同。 */
    bool connecting = false; /* 状态切换时是否存在连接任务。 */
    bool pending = false;    /* 是否存在待补投的恢复请求。 */
    bool no_work = false;    /* 本次调用是否无需执行链路操作。 */
    int wait_count = 0;      /* 等待连接任务退出的轮询次数。 */

    /* 先在锁内发布目标状态并截取一致快照：
       恢复遇到尚未退出的连接任务时只置 pending，由该任务在 done 阶段补投事件。 */
    taskENTER_CRITICAL(&s_connect.mux);
    unchanged = s_connect.suspended == suspended;
    s_connect.suspended = suspended;

    /* suspended 为假表示请求恢复；connecting 为真表示连接任务尚未退出。 */
    /* 本次请求恢复链路，且连接任务仍在运行时锁存恢复请求。 */
    if (!suspended && s_connect.connecting)
    {
        s_connect.resume_pending = true;
    }
    connecting = s_connect.connecting;
    pending = s_connect.resume_pending;
    taskEXIT_CRITICAL(&s_connect.mux);

    no_work = unchanged && !pending && !(suspended && connecting);

    /* no_work 为真表示同值调用既无待补投请求，也无需等待连接任务。 */
    /* 目标状态未变化、没有待恢复请求，且无需等待暂停中的连接任务时直接成功。 */
    if (no_work)
    {
        return ESP_OK;
    }

    /* suspend 必须先抑制自动重连，再等待在途连接任务退出；否则断开后会被立即拉起。 */
    ai_reconnect_suppress(suspended);

    /* suspended 为真表示需要收口当前云链路和对话业务。 */
    /* 目标状态为暂停时收口当前云链路及对话业务。 */
    if (suspended)
    {
        /* 最多等待 5 秒收口连接任务；超时由声学测试入口执行跨服务回滚。 */
        for (wait_count = 0; s_connect.connecting && wait_count < 500; wait_count++)
        {
            vTaskDelay(pdMS_TO_TICKS(10));
        }

        /* connecting 为真表示连接任务在等待上限内仍未退出。 */
        /* 等待上限结束后连接任务仍未退出时返回超时。 */
        if (s_connect.connecting)
        {
            return ESP_ERR_TIMEOUT;
        }
        ai_offline_keyword_on_wake(false);
        ai_dialogue_end_session(false);
        ai_book_stop();
        esp_err_t err = ai_ws_client_disconnect(); /* WebSocket 主动断开结果。 */

        /* err 非 ESP_OK 表示断开失败；客户端仍连接表示链路未实际收口。 */
        /* 主动断开返回错误，且客户端仍保持连接时返回断开错误。 */
        if (err != ESP_OK && ai_ws_client_is_connected())
        {
            return err;
        }
        joyinside_log_info(TAG, "AI cloud suspended for acoustic test");
    }
    /* connecting 为假表示可直接投递恢复连接事件。 */
    /* 本次请求恢复链路，且没有连接任务运行时直接投递连接事件。 */
    else if (!connecting)
    {
        esp_err_t err = post_cloud_connect(); /* 恢复连接事件投递结果。 */

        /* 投递失败时保留 pending，供后续恢复调用重试。 */
        taskENTER_CRITICAL(&s_connect.mux);
        s_connect.resume_pending = err != ESP_OK;
        taskEXIT_CRITICAL(&s_connect.mux);

        /* err 非 ESP_OK 表示恢复连接事件未成功投递。 */
        /* 恢复连接事件投递失败时返回投递错误。 */
        if (err != ESP_OK)
        {
            return err;
        }
        joyinside_log_info(TAG, "AI cloud resumed after acoustic test");
    }
    return ESP_OK;
}

/**
 * @brief 将连续对话静默秒数写入 Flash。
 * @param[in] seconds 静默秒数，范围1～3600。
 * @return ESP_OK表示成功；其他值表示参数错误或写入 Flash 失败。
 */
esp_err_t ai_cloud_write_silence_seconds_to_flash(uint16_t seconds)
{
    return ai_chat_timer_set_silence_seconds(seconds);
}

/**
 * @brief 查询当前连续对话静默秒数。
 * @return 当前静默秒数。
 */
uint16_t ai_cloud_get_silence_seconds(void)
{
    return ai_chat_timer_get_silence_seconds();
}

/**
 * @brief 结束当前对话，必要时等待云连接，并建立独立会话播报文本。
 * @param[in] text 待播报的NUL结尾UTF-8文本。
 * @return ESP_OK表示请求已发送；其他值表示参数、连接或发送失败。
 */
esp_err_t ai_cloud_speak_text(const char *text)
{
    /* 文本为空或首字符为空时拒绝创建无内容会话。 */
    if (!text || text[0] == '\0')
    {
        return ESP_ERR_INVALID_ARG;
    }

    /* 活动对话必须先向云端发送打断并释放旧MID，避免闹钟播报混入原会话。 */
    if (ai_dialogue_is_active())
    {
        ai_dialogue_end_session(true);
    }

    /* WebSocket未连接时请求建链，并在闹钟工作任务内有限等待。 */
    if (!ai_ws_client_is_connected())
    {
        esp_err_t connect_err = post_cloud_connect(); /* 云连接事件投递结果。 */
        /* 连接事件未能投递时直接返回错误。 */
        if (connect_err != ESP_OK)
        {
            return connect_err;
        }

        int waited_ms = 0; /* 已等待云连接的毫秒数。 */
        /* 尚未连接且未达到等待上限时继续轮询，不占用事件循环任务。 */
        while (!ai_ws_client_is_connected() && waited_ms < AI_SPEAK_CONNECT_TIMEOUT_MS)
        {
            vTaskDelay(pdMS_TO_TICKS(AI_SPEAK_CONNECT_POLL_MS));
            waited_ms += AI_SPEAK_CONNECT_POLL_MS;
        }
        /* 达到上限后仍未连接时返回超时，禁止使用无效会话发送。 */
        if (!ai_ws_client_is_connected())
        {
            return ESP_ERR_TIMEOUT;
        }
    }

    /* 独立播报复用当前连接：开一轮并换 MID，配置更新不重发。 */
    ai_session_begin_round();
    ai_outbound_mid_rotate();
    return ai_outbound_text_to_speech(text);
}

/* AI 云服务的生命周期注册描述符。 */
static const app_service_t s_service =
{
    .name = "ai_cloud",
    .init = ai_cloud_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

/**
 * @brief 获取 AI 云服务生命周期描述符。
 *
 * @return 指向静态服务描述符的非空指针。
 */
const app_service_t *ai_cloud_service(void)
{
    /* 返回 AI 云服务描述。 */
    return &s_service;
}
