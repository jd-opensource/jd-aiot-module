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
#include "ai_latency_trace.h"
/* ========================== svc_ai_cloud 框架卡 ==========================
 * 职责：AI 云链路协调（鉴权 → WebSocket → 会话 → 上下行音频 → 重连与 OTA 停语音）
 *
 *   来源（入口 5）             关键链路（本模块）                        去向（出口 7）
 * ① 事件总线 7 项 ──┬─► on_cloud_connect ─► 认领建链 ─► connect_task ─► ai_ws_client_connect
 *                   ├─► on_near_wake_win ─► 开一轮对话 ─► outbound_* ─► WS 发送
 *                   └─► on_ota_start / on_mcu_ota_end ──────────────► OTA 期间停/恢复语音
 * ② WS 下行帧 ─────► session_on_ws_data ─[前置条件]─► ws_handle_binary ─► play_feed（放音）
 * ③ US673 编码帧 ──► recv_encode ─[前置条件]─► ai_uplink_task ──────► send_bin（上云）
 * ④ US673 AT 帧 ───► dialogue_on_at_frame ────────────────────────► 字幕/ASR 文本
 * ⑤ 失败/状态变化 ─► app_event_post ──────────────────────────────► 事件总线
 *
 * [前置条件] 下行：云端已退出或本轮被打断则丢帧；上行：WS 已连且会话已就绪，否则丢帧不排队
 * 时序：WS 帧 →[前置条件]→ chat_timer_tick → 按 FEED_MAX_LEN 分块 → play_feed
 *       → book_on_tts_audio → 播完 AT 0x020D → on_reply_finished（结束本轮）
 * 文件职责：ai_cloud.c 协调 | ai_session.c 帧语义 | ai_uplink.c 拉帧 | ai_ws_client.c 传输
 *           ai_outbound.c 出站 | ai_book.c 有声书 | ai_dialogue.c AT 帧 | ai_reconnect.c 重连
 * ======================================================================== */

/* ============================ 事件目录 ============================
 * 本服务处理的事件与处理函数；表项顺序即注册顺序，决定同一事件的回调先后。
 * CLOUD_CONNECT 不在此表：它在 ai_cloud_init 阶段 1 单独注册，必须先于子模块初始化。
 * ================================================================== */

/* 表中处理函数的前向声明，顺序与 k_ai_cloud_subs 一致。 */
static void on_near_wake_win(const app_event_t *evt, void *ctx);
static void on_ai_cloud_connected(const app_event_t *evt, void *ctx);
static void on_reply_finished(const app_event_t *evt, void *ctx);
static void on_us673_restarted(const app_event_t *evt, void *ctx);
static void on_ota_start(const app_event_t *evt, void *ctx);
static void on_mcu_ota_end(const app_event_t *evt, void *ctx);

/* 子模块初始化完成后订阅的事件。 */
static const struct
{
    app_event_id_t      id;                                /* 订阅的事件主题 */
    app_event_handler_t handler;                           /* 该主题的处理函数 */
} k_ai_cloud_subs[] =
{
    { APP_EVT_NEAR_WAKE_WIN,      on_near_wake_win      }, /* 就近唤醒胜出：开一轮对话 */
    { APP_EVT_AI_CLOUD_CONNECTED, on_ai_cloud_connected }, /* 云端就绪：开上行会话 */
    { APP_EVT_AI_REPLY_FINISHED,  on_reply_finished     }, /* 回复播完：结束本轮 */
    { APP_EVT_US673_RESTARTED,    on_us673_restarted    }, /* US673 重启：重建链路 */
    { APP_EVT_OTA_START,          on_ota_start          }, /* OTA 开始：停会话 */
    { APP_EVT_MCU_OTA_END,        on_mcu_ota_end        }, /* OTA 结束：恢复会话 */
};

/* ============================ 任务目录 ============================
 * 本文件创建的任务规格集中在此，不从业务函数里就地构造。
 * ================================================================= */
static void connect_task(void *arg);                       /* 建链作业入口，定义见下文 */

static const app_task_spec_t k_connect_task_spec =
{
    .name = "ai_ws_conn",                                  /* 任务名，用于调试器与日志 */
    .fn = connect_task,                                    /* 建链作业入口 */
    .stack_bytes = APP_TASK_STACK_WS_CONNECT,              /* 栈大小 */
    .priority = APP_TASK_PRIO_WS_CLIENT,                   /* 优先级 */
    .core_id = APP_TASK_CORE_ANY,                          /* 不限制核心 */
    .caps = 0,                                             /* 使用默认堆 */
};

/* 语音闹钟等待云连接的最长时间。 */
#define AI_SPEAK_CONNECT_TIMEOUT_MS                        10000
/* 语音闹钟轮询云连接状态的间隔。 */
#define AI_SPEAK_CONNECT_POLL_MS                           100
/* 等待在途连接任务退出时每轮的轮询间隔。 */
#define CLOUD_SUSPEND_POLL_MS                              10
/* 等待在途连接任务退出的轮询次数，10 ms × 500 次即最多等 5 秒。 */
#define CLOUD_SUSPEND_WAIT_TRIES                           500

/* 日志模块标签，用于标识 AI 云服务输出。 */
static const char *TAG = "ai_cloud";

/* 暂停/恢复调用在锁内截取的一次性快照，避免调用方持有多个状态变量。 */
typedef struct
{
    bool state_changed;                                    /* 目标暂停状态与当前不同 */
    bool connecting;                                       /* 截取时是否有连接任务在运行 */
    bool no_work;                                          /* 本次调用是否无实际工作可做 */
} conn_snapshot_t;

/* AI 云连接控制状态。 */
static struct
{
    volatile bool connecting;                              /* 连接任务尚未结束标志。 */
    volatile bool suspended;                               /* 声学测试暂停云链路标志。 */
    volatile bool resume_pending;                          /* 连接任务退出后待恢复标志。 */
    portMUX_TYPE mux;                                      /* 连接状态读写保护锁。 */
} s_connect =
{
    .mux = portMUX_INITIALIZER_UNLOCKED,
};

/* 离线关键词模块是否已成功初始化。 */
static bool s_offline_keyword_ready;
/* 当前离线期间是否已播放过网络失败提示。 */
static bool s_offline_failure_announced;

/* 入口前向声明：服务描述符引用它，定义在文件末尾。 */
static esp_err_t ai_cloud_init(void *ctx);

/* AI 云服务的注册描述符。 */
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

/**
 * @brief 在锁内发布目标暂停状态、按需记住恢复请求，并返回一致快照。
 *
 * @param[in] suspended true 表示请求暂停，false 表示请求恢复。
 * @return 锁内截取的快照；no_work 为真表示本次调用无需再操作链路。
 * @note 恢复请求遇到尚未退出的连接任务时只置 resume_pending，由该任务结束时补投事件。
 */
static conn_snapshot_t conn_apply_suspended(bool suspended)
{
    conn_snapshot_t snap = { 0 }; /* 本次锁内截取的连接状态快照 */

    taskENTER_CRITICAL(&s_connect.mux);
    snap.state_changed = (s_connect.suspended != suspended);
    s_connect.suspended = suspended;

    /* 请求恢复且有在途任务时记住恢复请求。 */
    if (!suspended && s_connect.connecting)
    {
        s_connect.resume_pending = true;
    }

    snap.connecting = s_connect.connecting;
    /* 状态未变、无待补投请求、且无需等待在途任务时，本次调用无实际工作。 */
    snap.no_work = !snap.state_changed && !s_connect.resume_pending && !(suspended && snap.connecting);
    taskEXIT_CRITICAL(&s_connect.mux);

    return snap;
}

/**
 * @brief 在锁内复核暂停/在连状态并认领建链权，被拒不在此处打日志。
 *
 * @return true 表示已取得建链权；false 表示云链路已暂停或已有任务在连。
 */
static bool ai_cloud_claim_connect(void)
{
    bool claimed = false;    /* 本次是否取得建链权 */
    bool suspended = false;  /* 锁内截取的暂停状态 */
    bool connecting = false; /* 锁内截取的连接任务状态 */

    /* 暂停复核与建链权认领必须在同一临界区完成，消除检查后才进入暂停的窗口。 */
    taskENTER_CRITICAL(&s_connect.mux);
    suspended = s_connect.suspended;
    connecting = s_connect.connecting;
    /* 未暂停且没有在途任务时才认领。 */
    if (!suspended && !connecting)
    {
        s_connect.connecting = true;
        claimed = true;
    }
    taskEXIT_CRITICAL(&s_connect.mux);

    /* 已有任务在连属于重复请求，打一条告警便于排查；暂停中是正常抑制。 */
    if (connecting)
    {
        joyinside_log_warn(TAG, "AI cloud connect ignored: already connected/connecting");
    }

    return claimed;
}

/**
 * @brief 交还建链权并记住恢复请求，供任务创建失败时回滚。
 *
 * @return 无返回值。
 */
static void ai_cloud_release_connect(void)
{
    taskENTER_CRITICAL(&s_connect.mux);
    s_connect.connecting = false;
    s_connect.resume_pending = true;
    taskEXIT_CRITICAL(&s_connect.mux);
}

/**
 * @brief 连接任务结束：清除运行标志，消费待恢复请求并按需补投连接事件。
 *
 * @return 无返回值。
 */
static void ai_cloud_link_finish(void)
{
    bool reconnect = false; /* 退出后是否需要补投连接事件 */

    /* 在锁内同时清标志并判定补投，避免恢复线程与退出的任务各自建链。 */
    taskENTER_CRITICAL(&s_connect.mux);
    s_connect.connecting = false;
    /* 有待恢复请求且当前未暂停时才消费该请求。 */
    if (s_connect.resume_pending && !s_connect.suspended)
    {
        s_connect.resume_pending = false;
        reconnect = true;
    }
    taskEXIT_CRITICAL(&s_connect.mux);

    /* 补投失败时重新记住恢复请求，等下一次状态变化再恢复。 */
    if (reconnect && post_cloud_connect() != ESP_OK)
    {
        taskENTER_CRITICAL(&s_connect.mux);
        s_connect.resume_pending = true;
        taskEXIT_CRITICAL(&s_connect.mux);
    }
}

/**
 * @brief 按顺序执行建链三步：确认身份 → 检查是否允许建链 → 建立 WebSocket。
 *
 * @return ESP_OK 表示已发起建链；ESP_ERR_INVALID_STATE 表示被暂停状态拦截且不需要上报错误；
 *         其他错误码表示建链失败，调用方需上报云错误事件。
 * @note 连接结果由 ai_ws_client 的事件处理器发布，本函数不发布成功事件。
 */
static esp_err_t ai_cloud_link_up(void)
{
    /* 第 1 步：确认设备身份，身份不全时无法鉴权。 */
    if (ai_auth_ensure_botid() != ESP_OK)
    {
        joyinside_log_err(TAG, "botid provisioning failed; AI cloud connect aborted");
        return ESP_FAIL;
    }

    /* 第 2 步：暂停或 US673 正在 OTA 时禁止建链。 */
    if (s_connect.suspended || drv_us673_is_ota_running())
    {
        return ESP_ERR_INVALID_STATE;
    }

    /* 第 3 步：建立 WebSocket，成功与失败都由其事件处理器发布。 */
    if (ai_ws_client_connect() != ESP_OK)
    {
        joyinside_log_err(TAG, "AI cloud WebSocket connect failed");
        return ESP_FAIL;
    }

    return ESP_OK;
}

/**
 * @brief 恢复云链路：投递一次连接事件，失败时保留恢复请求供下次重试。
 *
 * @return ESP_OK 表示事件已投递；其他错误码表示投递失败。
 */
static esp_err_t ai_cloud_resume_post(void)
{
    esp_err_t err = post_cloud_connect(); /* 恢复连接事件的投递结果 */

    /* 投递失败时保留恢复请求，供后续恢复调用重试。 */
    taskENTER_CRITICAL(&s_connect.mux);
    s_connect.resume_pending = (err != ESP_OK);
    taskEXIT_CRITICAL(&s_connect.mux);

    /* 投递失败时向上返回错误。 */
    if (err != ESP_OK)
    {
        return err;
    }

    joyinside_log_info(TAG, "AI cloud resumed after acoustic test");
    return ESP_OK;
}

/**
 * @brief 暂停云链路：等在途任务退出后，结束对话、有声书与 WebSocket。
 *
 * @return ESP_OK 表示已结束；ESP_ERR_TIMEOUT 表示在途任务未在等待上限内退出；
 *         其他错误码表示 WebSocket 主动断开失败。
 */
static esp_err_t ai_cloud_suspend_teardown(void)
{
    int wait_count = 0; /* 等待在途连接任务退出的轮询次数 */
    esp_err_t err;      /* WebSocket 主动断开的结果 */

    /* 最多等待 5 秒；超时由声学测试入口执行跨服务回滚。 */
    for (wait_count = 0; s_connect.connecting && wait_count < CLOUD_SUSPEND_WAIT_TRIES; wait_count++)
    {
        vTaskDelay(pdMS_TO_TICKS(CLOUD_SUSPEND_POLL_MS));
    }

    /* 等待上限结束后任务仍未退出，无法安全断开。 */
    if (s_connect.connecting)
    {
        return ESP_ERR_TIMEOUT;
    }

    ai_offline_keyword_on_wake(false);
    ai_dialogue_end_session(false);
    ai_book_stop();

    err = ai_ws_client_disconnect();
    /* 断开报错但客户端仍连接时，链路实际没断开。 */
    if ((err != ESP_OK) && ai_ws_client_is_connected())
    {
        return err;
    }

    joyinside_log_info(TAG, "AI cloud suspended for acoustic test");
    return ESP_OK;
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

    /* 前置条件 1：US673 升级期间禁止建链。 */
    if (drv_us673_is_ota_running())
    {
        return;
    }

    /* 前置条件 2：WebSocket 已连接或正在连接时不重复建链。 */
    if (ai_ws_client_is_active())
    {
        joyinside_log_warn(TAG, "AI cloud connect ignored: already connected/connecting");
        return;
    }

    /* 前置条件 3：系统时间无效时无法校验 TLS 证书。 */
    if (!joyinside_time_is_valid())
    {
        joyinside_log_warn(TAG, "System time invalid, waiting for time sync");
        return;
    }

    /* 前置条件 4：暂停中或已有任务在连时放弃本次请求，判定与认领在同一临界区完成。 */
    if (!ai_cloud_claim_connect())
    {
        return;
    }

    /* 认领成功才起任务；创建失败要交还建链权并保留恢复请求。 */
    if (app_task_create(&k_connect_task_spec, NULL, NULL) != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to spawn AI cloud connect task");
        ai_cloud_release_connect();
    }
}

/* 云端未连接且本地关键词模块可用时的唤醒：关掉云会话，按是否已提示过选提示音。 */
static void ai_cloud_offline_keyword_wake(void)
{
    drv_us673_set_chat_active(false);
    ai_session_clear_ready();
    ai_dialogue_set_active(false);
    ai_chat_timer_stop();

    /* 本次离线还没提示过网络失败时播放失败提示，并记住已提示。 */
    if (!s_offline_failure_announced)
    {
        s_offline_failure_announced = true;
        drv_us673_play_prompt("wifi_connect_failed.mp3");
        return;
    }

    /* 已经提示过网络失败时改播常规唤醒提示。 */
    drv_us673_play_prompt("I_comeon.mp3");
}

/* 云端未连接且本地关键词模块不可用时的唤醒：只降级播放一次网络异常提示。 */
static void ai_cloud_offline_fallback_wake(void)
{
    /* 本次离线还没提示过网络失败时播放一次失败提示。 */
    if (!s_offline_failure_announced)
    {
        s_offline_failure_announced = true;
        drv_us673_play_prompt("wifi_connect_failed.mp3");
    }

    drv_us673_set_chat_active(false);
}

/* 云端未连接时的唤醒：本地关键词模块可用就走本地识别，否则只做降级提示。 */
static void ai_cloud_handle_offline_wake(void)
{
    /* 本地关键词模块可用时把本次唤醒交给它。 */
    if (s_offline_keyword_ready)
    {
        ai_offline_keyword_on_wake(true);
        ai_cloud_offline_keyword_wake();
        return;
    }

    ai_cloud_offline_fallback_wake();
}

/* 在线且已有对话时的唤醒：按用户打断处理。 */
static void ai_cloud_interrupt_wake(void)
{
    /* 先丢弃被中断轮次迟到的云音频与字幕，再通知智能体用户打断并播放提示音。 */
    ai_session_set_interrupt_muted(true);
    ai_outbound_send_interrupt();
    drv_us673_play_prompt("I_here2.mp3");
    ai_latency_round_reset();
}

/* 在线且没有对话时的唤醒：在热连接上开启新轮次。 */
static void ai_cloud_new_round_wake(void)
{
    /* 开轮只换 MID 和本地状态，配置更新由建连/重连路径各发一次。 */
    ai_session_begin_round();
    ai_latency_round_reset();
    ai_outbound_mid_rotate();

    /* 上行未可用（回执丢失或刚重连），或上次配置缺 MCP 凭据时补发一次。 */
    if (!ai_session_is_chat_ready() || ai_outbound_config_missing_mcp())
    {
        ai_outbound_config_send();
    }

    ai_dialogue_set_active(true);
    drv_us673_play_prompt("I_comeon.mp3");
}

/* 云端已连接时的唤醒：开一轮对话，已有对话则按用户打断处理。 */
static void ai_cloud_handle_online_wake(void)
{
    /* 本地关键词模块可用时通知它退出本地模式。 */
    if (s_offline_keyword_ready)
    {
        ai_offline_keyword_on_wake(false);
    }

    drv_us673_set_chat_active(true);

    /* 已有对话解释为用户打断；没有对话则开启新一轮。 */
    if (ai_dialogue_is_active())
    {
        ai_cloud_interrupt_wake();
    }
    else
    {
        ai_cloud_new_round_wake();
    }

    ai_chat_timer_tick();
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
    (void)evt;
    (void)ctx;

    /* 暂停中或 US673 升级中：只回应唤醒，不启动对话。 */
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

    /* 云端未连接时走离线提示，不启动对话。 */
    if (!ai_ws_client_is_connected())
    {
        ai_cloud_handle_offline_wake();
        return;
    }

    ai_cloud_handle_online_wake();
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
    /* 每条 WS 连接只发一次配置更新：先轮转 MID，再发送配置并等待回执。 */
    ai_outbound_mid_rotate();
    ai_outbound_config_send();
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

    /* suspended 为真表示会话已结束；OTA 运行表示升级期间忽略迟到的播放事件。 */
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
 * @brief 处理会话静默超时并结束当前对话。
 *
 * @return 无返回值。
 *
 * 运行于 chat-timer 工作任务；仅在 US673 停止播放、回复排空后进入。
 */
static void on_chat_timeout(void)
{
    /* suspended 为真表示会话已结束；OTA 运行表示升级期间忽略旧超时。 */
    /* 云链路已暂停，或 US673 正在 OTA 时禁止继续当前云业务。 */
    if (s_connect.suspended || drv_us673_is_ota_running())
    {
        return;
    }
    /* 当前没有活动对话轮次时忽略静默超时：独立 TTS（如云端语音闹钟）播完后
       不应再结束会话、播放 voice_exit，也不应向云端发送 CLIENT_INTERRUPT。 */
    if (!ai_dialogue_is_active())
    {
        joyinside_log_info(TAG, "chat timeout ignored: no active dialogue");
        return;
    }
    /* 走统一结束流程:停上行、通知云端、清本地状态、发 WRITE_DIALOGUE_STATUS(OVER)。 */
    /* 存在有声书续播请求时结束会话后恢复断点播放。 */
    if (ai_book_has_resume_pending())
    {
        /* 无内容轮打断了有声书:从断点续播,不播 voice_exit 结束提示(end_session 保留续播上下文)。 */
        ai_dialogue_end_session(true);
        ai_book_resume();
    }
    /* 没有有声书续播请求时结束会话并播放退出提示。 */
    else
    {
        ai_dialogue_end_session(true);
        /* 结束会话后异步播退出提示音；即使 end_session 的 play_reset 不执行操作也能播。 */
        drv_us673_play_prompt("voice_exit.mp3");
    }
    joyinside_log_info(TAG, "AI dialog session timed out; ended");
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
 * @brief 查询当前连续对话静默秒数。
 * @return 当前静默秒数。
 */
uint16_t ai_cloud_get_silence_seconds(void)
{
    return ai_chat_timer_get_silence_seconds();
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
 * @brief 暂停或恢复 AI 云链路及依赖唤醒的对话业务。
 *
 * @param[in] suspended true 表示暂停链路，false 表示恢复链路。
 * @return ESP_OK 表示状态切换成功，ESP_ERR_TIMEOUT 表示连接任务未及时退出，其他错误码表示链路操作失败。
 */
esp_err_t ai_cloud_set_suspended(bool suspended)
{
    /* 锁内发布目标状态、按需记住恢复请求，并截取一致快照。 */
    conn_snapshot_t snap = conn_apply_suspended(suspended);

    /* 同值调用且没有待补投请求、也无需等待在途任务时，本次调用无实际工作。 */
    if (snap.no_work)
    {
        return ESP_OK;
    }

    /* suspend 必须先抑制自动重连，再等待在途连接任务退出；否则断开后会被立即拉起。 */
    ai_reconnect_suppress(suspended);

    /* 目标为暂停时结束当前链路与对话业务。 */
    if (suspended)
    {
        return ai_cloud_suspend_teardown();
    }

    /* 目标为恢复且没有在途任务时直接投递恢复事件，有在途任务则等其结束时补投。 */
    if (!snap.connecting)
    {
        return ai_cloud_resume_post();
    }

    return ESP_OK;
}

/* 请求建链并在限定时间内等待连接成功。 */
static esp_err_t await_cloud_connect(void)
{
    /* 云连接事件投递结果。 */
    esp_err_t err = post_cloud_connect();

    /* 连接事件未能投递时直接返回错误。 */
    if (err != ESP_OK)
    {
        return err;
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
    return ESP_OK;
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
        esp_err_t err = await_cloud_connect();

        /* 建链失败或超时时不再上报播报请求。 */
        if (err != ESP_OK)
        {
            return err;
        }
    }

    /* 独立播报复用当前连接：开一轮并换 MID，配置更新不重发。 */
    ai_session_begin_round();
    ai_outbound_mid_rotate();
    return ai_outbound_text_to_speech(text);
}

/* 初始化会话、上行与对话计时器，任一失败都中止启动。 */
static esp_err_t ai_cloud_init_core_children(void)
{
    /* 当前子模块初始化的返回码。 */
    esp_err_t err = ai_session_init();

    /* 会话模块初始化失败时中止，后续步骤依赖会话状态。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "ai_session_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = ai_uplink_init();

    /* 上行任务创建失败时中止，否则编码帧无法上云。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "ai_uplink_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = ai_chat_timer_init(on_chat_timeout);

    /* 对话计时器初始化失败时中止，静默超时依赖该计时器。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "ai_chat_timer_init failed: %s", esp_err_to_name(err));
    }
    return err;
}

/* 初始化离线命令词，失败只降级为旧离线唤醒路径，不中止服务。 */
static void ai_cloud_init_offline_keyword(void)
{
    esp_err_t err = ai_offline_keyword_init();

    /* 离线命令词初始化失败时记录并保留旧离线唤醒路径。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG,
                          "ai_offline_keyword_init failed, using legacy offline wake: %s",
                          esp_err_to_name(err));
        return;
    }

    /* 离线命令词可用时置位，供唤醒路径判断是否走新模块。 */
    s_offline_keyword_ready = true;
}

/**
 * @brief 拉起 AI 云的子模块，调用顺序即启动顺序。
 *
 * @return ESP_OK 表示全部子模块初始化成功；其他错误码表示对应子模块失败。
 * @note 离线命令词初始化失败只降级为旧离线唤醒路径，不中止整个服务。
 */
static esp_err_t ai_cloud_init_children(void)
{
    /* 第 1 步：会话、上行与对话计时器。 */
    esp_err_t err = ai_cloud_init_core_children();

    /* 任一步失败都中止启动。 */
    if (err != ESP_OK)
    {
        return err;
    }

    /* 第 2 步：离线命令词，失败只降级。 */
    ai_cloud_init_offline_keyword();

    /* 第 3 步：重连模块，失败时断线后无法自动恢复。 */
    err = ai_reconnect_init();

    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "ai_reconnect_init failed: %s", esp_err_to_name(err));
    }
    return err;
}

/**
 * @brief 按 k_ai_cloud_subs 注册本服务其余的事件订阅。
 *
 * @param[in] ctx 服务注册时传入的订阅上下文，原样回传给处理函数。
 * @return ESP_OK 表示全部注册成功；其他错误码表示某个主题注册失败。
 */
static esp_err_t ai_cloud_subscribe_subs(void *ctx)
{
    size_t i;       /* 当前遍历的订阅表下标 */
    esp_err_t err;  /* 当前主题的注册返回码 */

    for (i = 0; i < sizeof(k_ai_cloud_subs) / sizeof(k_ai_cloud_subs[0]); i++)
    {
        err = app_event_subscribe(k_ai_cloud_subs[i].id, k_ai_cloud_subs[i].handler, ctx);
        /* 任一主题注册失败时返回，已注册的主题不回滚。 */
        if (err != ESP_OK)
        {
            joyinside_log_err(TAG,
                              "subscribe evt %d failed: %s",
                              (int)k_ai_cloud_subs[i].id,
                              esp_err_to_name(err));
            return err;
        }
    }

    return ESP_OK;
}

/**
 * @brief 接入外部输入：US673 AT 帧处理函数与恢复出厂处理钩子。
 *
 * @return 无返回值。
 */
static void ai_cloud_wire_inputs(void)
{
    /* 接收 AT 帧前先从 Flash 读取 TTS/ASR 字幕转发开关。 */
    ai_dialogue_init();
    svc_at_uart_set_dialogue_handler(ai_dialogue_on_at_frame, NULL);

    /* 提示音播放前停止内容生产。 */
    app_system_set_reset_teardown(on_reset_teardown);
}

/**
 * @brief 建链作业：三步建链 + 统一上报 + 统一结束，结束后自行删除任务。
 *
 * @param[in] arg 未使用的任务上下文。
 * @return 无返回值，任务结束时自行删除。
 */
static void connect_task(void *arg)
{
    (void)arg;

    esp_err_t err = ai_cloud_link_up(); /* 三步建链的结果 */

    /* 被暂停状态拦截不算错误，其余失败都要让上层知道云链路不可用。 */
    if ((err != ESP_OK) && (err != ESP_ERR_INVALID_STATE))
    {
        app_event_post(APP_EVT_AI_CLOUD_ERROR);
    }

    ai_cloud_link_finish();
    vTaskDelete(NULL);
}

/**
 * @brief 初始化 AI 云服务，共 4 步：连接事件 / 子模块 / 其余事件 / 外部输入。
 *
 * @param[in] ctx 服务注册时传入的订阅上下文。
 * @return ESP_OK 表示初始化成功，其他错误码表示对应步骤失败。
 * @note 步骤顺序不可调整：CLOUD_CONNECT 必须先于子模块初始化注册。
 */
static esp_err_t ai_cloud_init(void *ctx)
{
    esp_err_t err;  /* 各初始化阶段的返回码 */

    /* 阶段 1：云连接事件先于子模块初始化注册，顺序沿用原实现。 */
    err = app_event_subscribe(APP_EVT_CLOUD_CONNECT, on_cloud_connect, ctx);
    /* 云连接事件注册失败时无法接受建链请求，中止初始化。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_CLOUD_CONNECT: %s", esp_err_to_name(err));
        return err;
    }

    /* 阶段 2：拉起子模块（会话 / 上行 / 计时 / 离线词 / 重连）。 */
    err = ai_cloud_init_children();
    /* 任一子模块初始化失败时中止，后续阶段依赖其状态。 */
    if (err != ESP_OK)
    {
        return err;
    }

    /* 阶段 3：注册其余 6 个事件，明细见 k_ai_cloud_subs。 */
    err = ai_cloud_subscribe_subs(ctx);
    /* 任一主题注册失败时中止，避免半订阅状态继续初始化。 */
    if (err != ESP_OK)
    {
        return err;
    }

    /* 阶段 4：接入 US673 AT 帧与恢复出厂钩子。 */
    ai_cloud_wire_inputs();

    joyinside_log_info(TAG, "Init 'ai_cloud': auth + WebSocket + session/uplink/timer/reconnect wired");
    return ESP_OK;
}

/**
 * @brief 获取 AI 云服务的注册描述符。
 *
 * @return 指向静态服务描述符的非空指针。
 */
const app_service_t *ai_cloud_service(void)
{
    /* 返回 AI 云服务描述。 */
    return &s_service;
}
