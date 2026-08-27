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

static const char *TAG = "ai_cloud";

static volatile bool s_connecting;
static bool s_offline_keyword_ready;
static bool s_offline_failure_announced;

static void connect_task(void *arg)
{
    /* 配置设备身份并建立云端连接。 */
    (void)arg;

    if (ai_auth_ensure_botid() != ESP_OK) {
        joyinside_log_err(TAG, "botid provisioning failed; AI cloud connect aborted");
        app_event_post(APP_EVT_AI_CLOUD_ERROR);
        goto done;
    }

    if (drv_us673_is_ota_running()) {
        goto done;
    }
    if (ai_ws_client_connect() != ESP_OK) {
        joyinside_log_err(TAG, "AI cloud WebSocket connect failed");
        app_event_post(APP_EVT_AI_CLOUD_ERROR);
        goto done;
    }
    /* WS 事件处理器统一发布连接、断开和错误事件。 */

done:
    /* 释放连接中标记并结束任务。 */
    s_connecting = false;
    vTaskDelete(NULL);
}

static void on_cloud_connect(const app_event_t *evt, void *ctx)
{
    /* 校验 OTA、连接状态和系统时间。 */
    (void)evt;
    (void)ctx;

    if (drv_us673_is_ota_running()) {
        return;
    }
    /* 去抖：连接标记与客户端活动状态覆盖完整连接窗口，
       重复连接事件不会创建额外任务。该函数运行于事件泵，无需加锁。 */
    if (ai_ws_client_is_active() || s_connecting) {
        joyinside_log_warn(TAG, "AI cloud connect ignored: already connected/connecting");
        return;
    }
    if (!joyinside_time_is_valid()) {
        joyinside_log_warn(TAG, "System time invalid, waiting for time sync");
        return;
    }
    s_connecting = true;

    /* 创建独立任务执行阻塞式连接流程。 */
    const app_task_spec_t spec = {
        .name        = "ai_ws_conn",
        .fn          = connect_task,
        .stack_bytes = APP_TASK_STACK_WS_CONNECT,
        .priority    = APP_TASK_PRIO_WS_CLIENT,
        .core_id     = APP_TASK_CORE_ANY,
        .caps        = 0,
    };
    if (app_task_create(&spec, NULL, NULL) != ESP_OK) {
        joyinside_log_err(TAG, "Failed to spawn AI cloud connect task");
        s_connecting = false;
    }
}

/* Nearest-wake arbitration won (or bypassed), on the event-pump task.
   Player-channel resets run first (fixed order), then the prompt is chosen
   by connection/session state. svc_near_wake gates the raw US673 wake. */
static void on_near_wake_win(const app_event_t *evt, void *ctx)
{
    /* 先处理 OTA 期间的唤醒。 */
    (void)evt;
    (void)ctx;

    if (drv_us673_is_ota_running()) {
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

    bool offline = !ai_ws_client_is_connected();
    /* 离线时切换本地识别并选择提示音。 */
    if (s_offline_keyword_ready) {
        ai_offline_keyword_on_wake(offline);
        if (offline) {
            drv_us673_set_chat_active(false);
            ai_session_clear_ready();
            ai_dialogue_set_active(false);
            ai_chat_timer_stop();
            if (!s_offline_failure_announced) {
                s_offline_failure_announced = true;
                drv_us673_play_prompt("wifi_connect_failed.mp3");
            } else {
                drv_us673_play_prompt("I_comeon.mp3");
            }
            return;
        }
    }
    if (offline) {
        /* 离线模块不可用时，网络失败也只提示一次。 */
        if (!s_offline_failure_announced) {
            s_offline_failure_announced = true;
            drv_us673_play_prompt("wifi_connect_failed.mp3");
        }
        drv_us673_set_chat_active(false);
        return;
    }

    drv_us673_set_chat_active(true);
    /* 在线时按会话状态发送打断或开启新轮次。 */
    if (ai_dialogue_is_active()) {
        /* 会话中唤醒：通知智能体用户打断并播放提示音。 */
        ai_outbound_send_interrupt();
        drv_us673_play_prompt("I_here2.mp3");
    } else {
        /* 热连接上的新轮次：初始化会话并播放提示音；
           冷连接中的轮次由连接成功回调补齐。 */
        ai_outbound_session_begin();
        ai_dialogue_set_active(true);
        drv_us673_play_prompt("I_comeon.mp3");
    }
    ai_chat_timer_tick();
}

/* Link up (event-pump task): re-handshake and send init if a wake started a turn mid-connect. */
static void on_ai_cloud_connected(const app_event_t *evt, void *ctx)
{
    /* 连接成功后重置离线提示并补齐会话握手。 */
    (void)evt;
    (void)ctx;
    if (drv_us673_is_ota_running()) {
        return;
    }
    /* 云端恢复后，下一次离线允许重新提示网络失败。 */
    s_offline_failure_announced = false;
    ai_session_clear_ready();
    if (ai_dialogue_is_active()) {
        ai_outbound_session_begin();
    }
}

/* 会话静默超时收尾。运行于 chat-timer worker(播放已排空),可安全阻塞写 WS/CIAS。 */
static void on_chat_timeout(void)
{
    /* 忽略 OTA 期间的会话超时。 */
    if (drv_us673_is_ota_running()) {
        return;
    }
    /* 走统一收尾漏斗:停上行、通知云端、清本地状态、发 WRITE_DIALOGUE_STATUS(OVER)。 */
    if (ai_book_has_resume_pending()) {
        /* 无内容轮打断了有声书:从断点续播,不走 voice_exit 收尾(end_session 保留续播上下文)。 */
        ai_dialogue_end_session(true);
        ai_book_resume();
    } else {
        ai_dialogue_end_session(true);
        /* 收尾后异步播退出提示音;即使 end_session 的 play_reset 是 no-op 也能播。 */
        drv_us673_play_prompt("voice_exit.mp3");
    }
    joyinside_log_info(TAG, "AI dialog session timed out; ended");
}

/* Cloud reply finished playing (0x020d), on the event-pump task. Round-end processing. */
static void on_reply_finished(const app_event_t *evt, void *ctx)
{
    /* 处理回复播放完成并刷新静默窗口。 */
    (void)evt;
    (void)ctx;

    if (drv_us673_is_ota_running()) {
        return;
    }
    ai_book_on_reply_finished();

    /* 回复播放完成即活动边界，重新开启 15 秒静默窗口。 */
    ai_chat_timer_tick();
}

static void on_us673_restarted(const app_event_t *evt, void *ctx)
{
    /* US673 重启后恢复有声书状态。 */
    (void)evt;
    (void)ctx;
    if (drv_us673_is_ota_running()) {
        return;
    }
    ai_book_on_us673_restart();
}

/* OTA 开始后统一关闭语音链路。 */
static void on_ota_start(const app_event_t *evt, void *ctx)
{
    /* OTA 开始时静默语音链路并停止业务。 */
    (void)evt;
    (void)ctx;
    if (!drv_us673_is_ota_running() && drv_us673_ota_begin() != ESP_OK) {
        joyinside_log_err(TAG, "OTA voice quiesce failed");
    }
    ai_offline_keyword_on_wake(false);
    ai_reconnect_suppress(true);
    ai_dialogue_end_session(false);
    ai_book_stop();
}

static void on_mcu_ota_end(const app_event_t *evt, void *ctx)
{
    /* MCU OTA 结束后恢复语音并请求重连。 */
    (void)evt;
    (void)ctx;
    drv_us673_ota_resume();
    ai_reconnect_suppress(false);
    app_event_post(APP_EVT_CLOUD_CONNECT);
}

/* Factory-reset teardown (called synchronously by app_system): stop the book
   download, suppress reconnect, close the WS so cloud producers don't collide
   with reset.mp3 over the play channel. Deliberately not end_session() — the
   EXIT_WAKE_UP/OVER courtesies are pointless right before esp_restart(). */
static void on_reset_teardown(void)
{
    /* 停止内容生产并关闭云端链路，为恢复出厂让出播放通道。 */
    ai_book_stop();               /* 取消下载并清除续播上下文 */
    drv_us673_reset_owner();      /* 在 reset.mp3 入队前废弃旧有声书所有者 */
    ai_reconnect_suppress(true);  /* 主动关闭时禁止自动重连 */
    (void)ai_ws_client_disconnect();
    joyinside_log_info(TAG, "AI cloud torn down for factory reset");
}

static esp_err_t ai_cloud_init(void *ctx)
{
    /* 依次初始化云端会话、上行和定时组件。 */
    esp_err_t err = app_event_subscribe(APP_EVT_CLOUD_CONNECT, on_cloud_connect, ctx);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_CLOUD_CONNECT: %s", esp_err_to_name(err));
        return err;
    }

    err = ai_session_init();
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "ai_session_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = ai_uplink_init();
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "ai_uplink_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = ai_chat_timer_init(on_chat_timeout);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "ai_chat_timer_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = ai_offline_keyword_init();
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "ai_offline_keyword_init failed, using legacy offline wake: %s",
                          esp_err_to_name(err));
    } else {
        s_offline_keyword_ready = true;
    }

    err = ai_reconnect_init();
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "ai_reconnect_init failed: %s", esp_err_to_name(err));
        return err;
    }

    /* 订阅唤醒及云端、播放、OTA 状态事件。 */
#ifdef CONFIG_NEAR_WAKE_ENABLE_DEFAULT
    err = app_event_subscribe(APP_EVT_NEAR_WAKE_WIN, on_near_wake_win, ctx);
#else
    /* 未编译近场唤醒时，直接响应 US673 唤醒。 */
    err = app_event_subscribe(APP_EVT_WAKEUP, on_near_wake_win, ctx);
#endif
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_WAKEUP: %s", esp_err_to_name(err));
        return err;
    }

    err = app_event_subscribe(APP_EVT_AI_CLOUD_CONNECTED, on_ai_cloud_connected, ctx);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_AI_CLOUD_CONNECTED: %s", esp_err_to_name(err));
        return err;
    }

    err = app_event_subscribe(APP_EVT_AI_REPLY_FINISHED, on_reply_finished, ctx);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_AI_REPLY_FINISHED: %s", esp_err_to_name(err));
        return err;
    }

    err = app_event_subscribe(APP_EVT_US673_RESTARTED, on_us673_restarted, ctx);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_US673_RESTARTED: %s", esp_err_to_name(err));
        return err;
    }

    err = app_event_subscribe(APP_EVT_OTA_START, on_ota_start, ctx);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to subscribe APP_EVT_OTA_START: %s", esp_err_to_name(err));
        return err;
    }
    err = app_event_subscribe(APP_EVT_MCU_OTA_END, on_mcu_ota_end, ctx);
    if (err != ESP_OK) {
        return err;
    }

    /* 将入站对话命令交给本服务处理。 */
    ai_dialogue_init();   /* 接收帧前恢复持久化的 TTS/ASR 字幕转发开关 */
    svc_at_uart_set_dialogue_handler(ai_dialogue_on_at_frame, NULL);

    /* 注入恢复出厂收尾钩子，确保提示音前停止内容生产。 */
    app_system_set_reset_teardown(on_reset_teardown);

    joyinside_log_info(TAG, "Init 'ai_cloud': auth + WebSocket + session/uplink/timer/reconnect wired");
    return ESP_OK;
}

static const app_service_t s_service = {
    .name = "ai_cloud",
    .init = ai_cloud_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

const app_service_t *ai_cloud_service(void)
{
    /* 返回 AI 云服务描述。 */
    return &s_service;
}
